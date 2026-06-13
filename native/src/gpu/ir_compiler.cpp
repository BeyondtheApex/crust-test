/**
 * @file ir_compiler.cpp
 * @brief DensityIR → GLSL 编译器实现
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/ir_compiler.h"
#include "gpu/WorldgenBufferLayout.h"
#include "gpu/BuiltinIRNodeGenerators.h"
#include "gpu/ir_plugin.h"
#include "gpu/GpuCommon.h"
#include "gpu/region_cache2d_glsl.h"
#include "gpu/SectionBatchSSBO.h" // for SectionBatchLimits::MAX_SECTIONS_PER_BATCH
#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include <iomanip>
#include <algorithm>
#include <stdexcept>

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
      m_isStandaloneBody = false; // 完整着色器模式
      m_phase1InterpCode.clear();
      m_currentIR = &ir;
      m_mainIR = &ir;         // 保存主 IR 引用
      m_noiseIndexOffset = 0; // 重置噪声索引偏移 (单独编译时不需要偏移)

      auto clearCompileState = [this]() {
        m_currentIR = nullptr;
        m_mainIR = nullptr;
      };

      // 从 NoiseSettings 初始化 interpLayout (用于 Phase 1 Interp shader workgroup 大小)
      m_interpLayout.recalculate(m_config.noiseSettings);

      // 验证 IR
      if (ir.nodes.empty())
      {
        result.success = false;
        result.errorMessage = "Empty IR: no nodes to compile";
        clearCompileState();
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
          clearCompileState();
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
          ShaderBuildResult phase1Build = compilePhase1InterpShader();
          if (!phase1Build.success)
          {
            result.success = false;
            result.errorMessage = "Phase 1 Interp shader build failed: " + phase1Build.errorMessage;
            clearCompileState();
            return result;
          }
          result.phase1InterpGlslCode = phase1Build.glslCode;
          result.phase1InterpSpirvCode = std::move(phase1Build.spirvCode);
          result.phase1InterpGlslHash = phase1Build.glslHash;
          result.phase1InterpSpirvHash = phase1Build.spirvHash;
          m_phase1InterpCode = result.phase1InterpGlslCode;
        }

        // Phase 2: 密度计算 (常规变体 — Beardifier = 0)
        m_code.str("");
        m_code.clear();
        m_tempVarCounter = 0;
        m_nodeVarMap.clear();
        m_beardifierEnabled = false;

        ShaderBuildResult phase2Build = compilePhase2Shader();
        if (!phase2Build.success)
        {
          result.success = false;
          result.errorMessage = "Phase 2 shader build failed: " + phase2Build.errorMessage;
          clearCompileState();
          return result;
        }
        result.glslCode = phase2Build.glslCode;
        result.spirvCode = std::move(phase2Build.spirvCode);
        result.glslHash = phase2Build.glslHash;
        result.spirvHash = phase2Build.spirvHash;

        // 填充结果
        result.success = true;
        result.nodeCount = static_cast<uint32_t>(ir.nodes.size());
        result.tempVarCount = m_tempVarCounter;
        result.hasBeardifier = m_hasBeardifier;

        // Phase 2 Beardifier 变体 (若 IR 含 Beardifier 节点)
        if (m_hasBeardifier)
        {
          m_code.str("");
          m_code.clear();
          m_tempVarCounter = 0;
          m_nodeVarMap.clear();
          m_beardifierEnabled = true;

          ShaderBuildResult beardifierBuild = compilePhase2Shader();
          if (!beardifierBuild.success)
          {
            result.success = false;
            result.errorMessage = "Phase 2 Beardifier shader build failed: " + beardifierBuild.errorMessage;
            clearCompileState();
            return result;
          }
          result.phase2BeardifierCode = beardifierBuild.glslCode;
          result.phase2BeardifierSpirvCode = std::move(beardifierBuild.spirvCode);
          result.phase2BeardifierGlslHash = beardifierBuild.glslHash;
          result.phase2BeardifierSpirvHash = beardifierBuild.spirvHash;
          m_beardifierEnabled = false;

          GPU_LOG_INFO("[IRCompiler] Beardifier variant compiled ({} bytes GLSL)",
                       result.phase2BeardifierCode.size());
        }

        GPU_LOG_INFO("[IRCompiler] Compiled {} nodes: 2D custom={}, Interp={}, CacheAll={}",
                     result.nodeCount, customCache2dCount, interpNodeCount, cacheAllNodeCount);
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Compilation failed: ") + e.what();
        GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
      }

      clearCompileState();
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
      emitComment("布局: [slot][noiseType][pointIndex], 每 slot (11+N)*16 floats");
      emitComment("边界点 (grid=4) 从相邻 Chunk 读取");
      emit("layout(set = 0, binding = 5) readonly buffer Cache2DPool {");
      emit("    float data[];  // slotBase + noiseType * 16 + idx2d");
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

      // 噪声数据访问函数 (从 uNoiseData SSBO 读取, 包含在 common/noise/access.glsl)
      emit("#include \"worldgen/common/noise/access.glsl\"");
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
        emit("    int perm[256];");
        emit("    float xo, yo, zo;");
        emit("    float _pad;");
        emit("};");
        emit("");
        emit("layout(set = 1, binding = 3) buffer EndIslandData {");
        emit("    uint endIslandCount;");
        emit("    uint dataOffset;");
        emit("    uint reserved[2];");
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

      if (hasBeardifier && m_beardifierEnabled)
      {
        emitComment("--- Set 2, Binding 0: Beardifier 动态数据 (SSBO, per-chunk) ---");
        emitComment("地形调整类型: NONE=0, BURY=1, BEARD_THIN=2, BEARD_BOX=3, ENCAPSULATE=4");
        emitComment("数据布局: Header(16B) + BeardifierPiece[pieceCount] + BeardifierJunction[junctionCount]");
        emitComment("与 C++ SectionBatchQueue.h 的 BeardifierRigid / BeardifierJunction 一致");
        emit("");
        emit("struct BeardifierPiece {");
        emit("    int minX, minY, minZ;   // BoundingBox 最小坐标");
        emit("    int maxX, maxY, maxZ;   // BoundingBox 最大坐标");
        emit("    int groundLevelDelta;   // 地面高度偏移");
        emit("    uint terrainAdjustment; // 调整类型枚举 (uint32, 与 C++ / Java 一致)");
        emit("};  // 32 bytes, 与 C++ BeardifierRigid 一致 (8 × int32/uint32)");
        emit("");
        emit("struct BeardifierJunction {");
        emit("    int sourceX;");
        emit("    int sourceGroundY;  // 直接使用地面 Y, 无需 delta 转换");
        emit("    int sourceZ;");
        emit("};  // 12 bytes, 与 C++ BeardifierJunction 一致");
        emit("");
        emit("layout(std430, set = 2, binding = 0) readonly buffer BeardifierData {");
        emit("    uint pieceCount;");
        emit("    uint junctionCount;");
        emit("    uint _pad0;");
        emit("    uint _pad1;");
        emit("    uint rawData[];  // BeardifierPiece[pieceCount] + BeardifierJunction[junctionCount]");
        emit("} uBeardifier;");
        emit("");

        // 记录需要生成 Beardifier 函数
        m_hasBeardifier = true;
      }
      else if (hasBeardifier)
      {
        // 非 Beardifier 变体: 仅记录标志，不生成 SSBO 声明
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
      emit("#include \"worldgen/common/noise/normal.glsl\"");
      emit("");

      // 与 emitBindings() 保持一致：使用 blendedNoiseData 判断是否需要 BlendedNoise 支持
      // 这确保 SSBO 声明和函数定义同步
      if (!m_currentIR->blendedNoiseData.empty())
      {
        emit("#include \"worldgen/common/noise/blended.glsl\"");
        emit("");
      }

      // EndIsland 需要 SimplexNoise2D 和 getEndIslandHeight 函数
      if (!m_currentIR->endIslandData.empty())
      {
        emit("#include \"worldgen/common/noise/end_island.glsl\"");
        emit("");
      }

      // PerlinSimplexNoise 需要 2D simplex noise 和多八度采样函数
      if (!m_currentIR->perlinSimplexData.empty())
      {
        emit("#include \"worldgen/common/noise/perlin_simplex.glsl\"");
        emit("");
      }

      // Beardifier 需要结构地形平滑算法 (仅 Beardifier 变体)
      if (m_hasBeardifier && m_beardifierEnabled)
      {
        emit("#include \"worldgen/common/beardifier/core.glsl\"");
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
      registerDefaultIRNodeGenerators();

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
          CodeGenContext ctx(this, nodeIdx);
          resultVar = generator->generate(node, ctx);
          m_nodeVarMap[nodeIdx] = resultVar;
          return resultVar;
        }
      }

      throw std::runtime_error("No IR node generator registered for " +
                               nodeTypeToString(node.type));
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
    // 两阶段编译 - Phase 1 Interpolated Shader (3D 角点预计算)
    // ============================================================================

    // ============================================================================
    // 两阶段编译 - Phase 1 Interpolated Shader (3D 角点预计算)
    // ============================================================================

    ShaderBuildResult DensityIRCompiler::compilePhase1InterpShader()
    {
      // ========================================================================
      // Phase 1 Interpolated: 预计算 3D 噪声的角点值 (模板化版本)
      //
      // 使用 ShaderPreprocessor + ${VAR} 注入替代原始 GLSL 字符串拼接。
      // 静态 GLSL 部分位于 phase1_interp.comp.glsl.in 及其包含的模板文件中。
      // 动态生成部分 (噪声库、per-node SSA body) 注册为虚拟源。
      // ========================================================================

      if (!m_cache3dAnalysis || m_cache3dAnalysis->interpEntries.empty())
      {
        m_phase1InterpCode.clear();
        ShaderBuildResult empty;
        empty.success = true;
        return empty;
      }

      size_t interpCount = m_cache3dAnalysis->interpEntries.size();

      // ========================================================================
      // 1. 准备噪声库生成源 (基于主 IR)
      // ========================================================================
      std::string noiseLibrarySrc;
      {
        std::ostringstream savedCode;
        savedCode << m_code.str();
        m_code.str("");
        m_code.clear();

        emitNoiseLibrary();
        noiseLibrarySrc = m_code.str();

        m_code.str("");
        m_code.clear();
        m_code << savedCode.str();
      }

      // ========================================================================
      // 2. 准备 per-node unrolled SSA body 生成源
      // ========================================================================
      std::string nodeLoopSrc;
      {
        m_nodeVarMap.clear();
        m_inPhase2 = false;
        m_inPhase1Interp = true;

        const DensityIR *savedIR = m_currentIR;
        IRType savedIRType = m_currentIRType;
        uint32_t savedNoiseOffset = m_noiseIndexOffset;

        std::ostringstream nodeLoop;
        nodeLoop << "    // === 编译期展开，计算所有 " << interpCount
                 << " 个 Interpolated 节点 ===\n";
        nodeLoop << "    // Point-First 内存布局: 相邻线程写入相邻的点组\n\n";

        for (size_t idx = 0; idx < m_cache3dAnalysis->interpEntries.size(); idx++)
        {
          const auto &entry = m_cache3dAnalysis->interpEntries[idx];

          const DensityIR *targetIR = getIRForIRType(entry.irType);
          if (!targetIR || entry.nodeIndex >= targetIR->nodes.size())
          {
            nodeLoop << "\n    // [ERROR] Invalid IR type or node index for slot "
                     << entry.slotIndex << "\n";
            continue;
          }
          m_currentIR = targetIR;
          m_currentIRType = entry.irType;
          m_noiseIndexOffset = getPhase1InterpNoiseOffset(entry.irType);

          const IRNode &interpNode = targetIR->nodes[entry.nodeIndex];

          nodeLoop << "    // Node slot " << entry.slotIndex
                   << " (IRType=" << static_cast<int>(entry.irType) << ")\n";
          nodeLoop << "    {\n";

          m_code.str("");
          m_code.clear();
          std::string childVar = visitNode(interpNode.child1);

          std::string childCode = m_code.str();
          std::istringstream iss(childCode);
          std::string line;
          while (std::getline(iss, line))
          {
            nodeLoop << "        " << line << "\n";
          }

          nodeLoop << "        uInterpOut.interpData[baseOutIdx + "
                   << entry.slotIndex << "u] = " << childVar << ";\n";
          nodeLoop << "    }\n";

          m_nodeVarMap.clear();
        }

        m_noiseIndexOffset = savedNoiseOffset;
        m_currentIR = savedIR;
        m_currentIRType = savedIRType;
        m_inPhase1Interp = false;

        nodeLoopSrc = nodeLoop.str();
      }

      // ========================================================================
      // 3. 准备 ShaderPreprocessor 参数
      // ========================================================================

      RegionCache2DConfig cache2dConfig;
      cache2dConfig.customNoiseCount = m_cache2dLayout.customNoiseCount;
      cache2dConfig.regionPoolBinding = 3;
      uint32_t slotSizeUints = static_cast<uint32_t>(cache2dConfig.slotSizeBytes() / sizeof(uint32_t));
      uint32_t skipSamplingYOffsetUints = static_cast<uint32_t>(cache2dConfig.skipSamplingYOffsetBytes() / sizeof(uint32_t));

      const DensityIR &ir = *m_currentIR;
      bool hasBlendedNoise = !ir.blendedNoiseData.empty();
      bool hasEndIsland = !ir.endIslandData.empty();
      bool hasPerlinSimplex = !ir.perlinSimplexData.empty();

      WorldgenShaderBuildDescriptor desc;
      desc.shaderName = "worldgen.phase1.interp";
      desc.rootSourceName = "worldgen/phase1_interp.comp.glsl.in";
      desc.shaderType = ShaderType::Compute;
      desc.entryPoint = "main";
      desc.dumpGlsl = true;
      desc.dumpGlslPath = "phase1_interp_shader.glsl";
      desc.preprocessOptions.emitLineMarkers = false;

      desc.virtualSource(
          "worldgen/generated/phase1_noise_library.glsl",
          noiseLibrarySrc,
          "generated:phase1_noise_library");
      desc.virtualSource(
          "worldgen/generated/phase1_node_loop.glsl",
          nodeLoopSrc,
          "generated:phase1_node_loop");

      // Cache2D 参数
      desc.define("CUSTOM_NOISE_COUNT", std::to_string(cache2dConfig.customNoiseCount));
      desc.define("REGION_POOL_BINDING", std::to_string(cache2dConfig.regionPoolBinding));
      desc.define("CACHE2D_SLOT_SIZE_UINTS", std::to_string(slotSizeUints));
      desc.define("REGION_SKIP_SAMPLING_Y_OFFSET_UINTS", std::to_string(skipSamplingYOffsetUints));

      // Set 0 绑定索引
      desc.define("PHASE1_TASK_BINDING", std::to_string(WorldgenDescriptorBindings::Phase1::TASKS));
      desc.define("PHASE1_PREFIX_SUM_BINDING", std::to_string(WorldgenDescriptorBindings::Phase1::PREFIX_SUM));
      desc.define("PHASE1_INTERP_OUT_BINDING", std::to_string(WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT));
      desc.define("PHASE1_REGION_POOL_BINDING", std::to_string(WorldgenDescriptorBindings::Phase1::REGION_POOL));
      desc.define("PHASE1_GLOBAL_CONFIG_BINDING", std::to_string(WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG));
      desc.define("PHASE1_COLUMN_INFO_BINDING", std::to_string(WorldgenDescriptorBindings::Phase1::COLUMN_INFO));

      // Set 1 条件绑定标志
      desc.define("HAS_BLENDED_NOISE", hasBlendedNoise ? "1" : "0");
      desc.define("HAS_END_ISLAND", hasEndIsland ? "1" : "0");
      desc.define("HAS_PERLIN_SIMPLEX", hasPerlinSimplex ? "1" : "0");

      // 节点计数
      desc.define("INTERP_NODE_COUNT", std::to_string(interpCount));

      // ========================================================================
      // 4. 构建模板 (${VAR} 替换 + #include 解析 + GLSL 编译)
      // ========================================================================

      ShaderBuilder shaderBuilder;
      ShaderBuildResult result = shaderBuilder.build(makeWorldgenShaderBuildRequest(desc));

      if (!result.success)
      {
        GPU_LOG_ERROR("[IRCompiler] Phase 1 Interp shader build failed: {}",
                      result.errorMessage.c_str());
        m_phase1InterpCode.clear();
        return result;
      }

      m_phase1InterpCode = result.glslCode;
      return result;
    }

    // ============================================================================
    // 两阶段编译 - Phase 2 Shader (扁平化架构)
    // ============================================================================

    ShaderBuildResult DensityIRCompiler::compilePhase2Shader()
    {
      // ========================================================================
      // Phase 2 Density: per-block density evaluation (模板化版本)
      //
      // 使用 ShaderPreprocessor + ${VAR} 注入替代原始 GLSL 字符串拼接。
      // 静态 GLSL 部分位于 phase2_density.comp.glsl.in 及其包含的模板文件中。
      // 动态生成部分 (噪声库、SSA body) 注册为虚拟源或 define。
      // ========================================================================

      // ========================================================================
      // 1. 准备噪声库生成源 (基于当前 IR)
      // ========================================================================
      std::string noiseLibrarySrc;
      {
        std::ostringstream savedCode;
        savedCode << m_code.str();
        m_code.str("");
        m_code.clear();

        emitNoiseLibrary();
        noiseLibrarySrc = m_code.str();

        m_code.str("");
        m_code.clear();
        m_code << savedCode.str();
      }

      // ========================================================================
      // 2. 准备 FinalDensity SSA body 生成源
      // ========================================================================
      std::string finalDensityBody;
      std::string finalDensityVar;
      {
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

        finalDensityBody = m_code.str();
        finalDensityVar = resultVar;
      }

      // ========================================================================
      // 3. 准备 veinToggle / veinRidged SSA body (如果启用)
      // ========================================================================
      std::string veinToggleBody, veinToggleVar;
      std::string veinRidgedBody, veinRidgedVar;
      bool hasVeinToggle = false;
      bool hasVeinRidged = false;

      if (m_config.enableVeinOutputChannels)
      {
        const DensityIR *savedIR = m_currentIR;
        IRType savedIRType = m_currentIRType;
        uint32_t savedNoiseOffset = m_noiseIndexOffset;

        // veinToggle
        if (m_config.veinToggleIR)
        {
          hasVeinToggle = true;
          m_code.str("");
          m_code.clear();
          m_nodeVarMap.clear();
          m_currentIR = m_config.veinToggleIR;
          m_currentIRType = IRType::VeinToggle;
          if (m_cache2dAnalysis)
          {
            m_noiseIndexOffset = m_cache2dAnalysis->getNoiseOffset(IRType::VeinToggle);
          }

          uint32_t root = m_config.veinToggleIR->rootIndex;
          std::string var = visitNode(root);
          veinToggleBody = m_code.str();
          veinToggleVar = var;
        }

        // veinRidged
        if (m_config.veinRidgedIR)
        {
          hasVeinRidged = true;
          m_code.str("");
          m_code.clear();
          m_nodeVarMap.clear();
          m_currentIR = m_config.veinRidgedIR;
          m_currentIRType = IRType::VeinRidged;
          if (m_cache2dAnalysis)
          {
            m_noiseIndexOffset = m_cache2dAnalysis->getNoiseOffset(IRType::VeinRidged);
          }

          uint32_t root = m_config.veinRidgedIR->rootIndex;
          std::string var = visitNode(root);
          veinRidgedBody = m_code.str();
          veinRidgedVar = var;
        }

        // 恢复原始 IR 状态
        m_currentIR = savedIR;
        m_currentIRType = savedIRType;
        m_noiseIndexOffset = savedNoiseOffset;
      }

      // ========================================================================
      // 4. 计算所有 #define 值
      // ========================================================================
      const DensityIR &ir = *m_currentIR;
      bool hasNoiseData = !ir.noiseData.empty();
      bool hasBlendedNoise = !ir.blendedNoiseData.empty();
      bool hasEndIsland = !ir.endIslandData.empty();
      bool hasPerlinSimplex = !ir.perlinSimplexData.empty();
      bool needSet1Bindings = hasNoiseData || hasBlendedNoise || hasEndIsland || hasPerlinSimplex;
      bool hasCacheAll = m_cache3dAnalysis && !m_cache3dAnalysis->cacheAllEntries.empty();

      RegionCache2DConfig cache2dConfig;
      cache2dConfig.customNoiseCount = m_cache2dLayout.customNoiseCount;
      cache2dConfig.regionPoolBinding = 4; // Phase 2 使用 binding 4
      uint32_t slotSizeUints = static_cast<uint32_t>(cache2dConfig.slotSizeBytes() / sizeof(uint32_t));
      uint32_t skipSamplingYOffsetUints = static_cast<uint32_t>(cache2dConfig.skipSamplingYOffsetBytes() / sizeof(uint32_t));

      uint32_t pts = 4096;       // POINTS_PER_TASK
      uint32_t ptsShift = 12;    // POINTS_PER_TASK_SHIFT = log2(4096)

      // ========================================================================
      // 5. 设置 ShaderBuilder 描述
      // ========================================================================
      WorldgenShaderBuildDescriptor desc;
      desc.shaderName = m_beardifierEnabled ? "worldgen.phase2.density.beardifier" : "worldgen.phase2.density";
      desc.rootSourceName = "worldgen/phase2_density.comp.glsl.in";
      desc.shaderType = ShaderType::Compute;
      desc.entryPoint = "main";
      desc.dumpGlsl = true;
      desc.dumpGlslPath = m_beardifierEnabled ? "phase2_density_beardifier_shader.glsl" : "phase2_density_shader.glsl";
      desc.preprocessOptions.emitLineMarkers = false;

      desc.virtualSource(
          "worldgen/generated/phase2_noise_library.glsl",
          noiseLibrarySrc,
          "generated:phase2_noise_library");

      // Cache2D 参数
      desc.define("CUSTOM_NOISE_COUNT", std::to_string(cache2dConfig.customNoiseCount));
      desc.define("REGION_POOL_BINDING", std::to_string(cache2dConfig.regionPoolBinding));
      desc.define("CACHE2D_SLOT_SIZE_UINTS", std::to_string(slotSizeUints));
      desc.define("REGION_SKIP_SAMPLING_Y_OFFSET_UINTS", std::to_string(skipSamplingYOffsetUints));

      // Set 0 绑定索引
      desc.define("PHASE2_TASK_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::TASKS));
      desc.define("PHASE2_PREFIX_SUM_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::PREFIX_SUM));
      desc.define("PHASE2_COLUMN_INFO_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::COLUMN_INFO));
      desc.define("PHASE2_INTERP_INPUT_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::INTERP_INPUT));
      desc.define("PHASE2_REGION_POOL_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::REGION_POOL));
      desc.define("PHASE2_DENSITY_OUTPUT_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::DENSITY_OUTPUT));
      desc.define("PHASE2_GLOBAL_CONFIG_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG));
      desc.define("PHASE2_CACHE_ALL_BINDING", std::to_string(WorldgenDescriptorBindings::Phase2::CACHE_ALL_IN_CELL));

      // 条件标志
      desc.define("HAS_CACHE_ALL", hasCacheAll ? "1" : "0");
      desc.define("HAS_SET1_BINDINGS", needSet1Bindings ? "1" : "0");
      desc.define("HAS_BLENDED_NOISE", hasBlendedNoise ? "1" : "0");
      desc.define("HAS_END_ISLAND", hasEndIsland ? "1" : "0");
      desc.define("HAS_PERLIN_SIMPLEX", hasPerlinSimplex ? "1" : "0");

      // 任务大小
      desc.define("POINTS_PER_TASK", std::to_string(pts));
      desc.define("POINTS_PER_TASK_SHIFT", std::to_string(ptsShift));

      // Vein 输出
      desc.define("ENABLE_VEIN_OUTPUT", m_config.enableVeinOutputChannels ? "1" : "0");
      desc.define("MAX_SECTIONS", std::to_string(m_config.maxSectionsPerBatch));
      desc.define("HAS_VEIN_TOGGLE", hasVeinToggle ? "1" : "0");
      desc.define("HAS_VEIN_RIDGED", hasVeinRidged ? "1" : "0");

      // SSA body
      desc.define("FINAL_DENSITY_BODY", finalDensityBody);
      desc.define("FINAL_DENSITY_VAR", finalDensityVar);
      desc.define("VEIN_TOGGLE_BODY", hasVeinToggle ? veinToggleBody : "");
      desc.define("VEIN_TOGGLE_VAR", hasVeinToggle ? veinToggleVar : "0.0");
      desc.define("VEIN_RIDGED_BODY", hasVeinRidged ? veinRidgedBody : "");
      desc.define("VEIN_RIDGED_VAR", hasVeinRidged ? veinRidgedVar : "0.0");

      // ========================================================================
      // 6. 构建模板 (${VAR} 替换 + #include 解析 + GLSL 编译)
      // ========================================================================
      ShaderBuilder shaderBuilder;
      ShaderBuildResult result = shaderBuilder.build(makeWorldgenShaderBuildRequest(desc));

      if (!result.success)
      {
        GPU_LOG_ERROR("[IRCompiler] Phase 2 shader build failed: {}",
                      result.errorMessage.c_str());
        return result;
      }

      m_code.str("");
      m_code.clear();
      m_code << result.glslCode;
      return result;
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
      m_isStandaloneBody = true; // 独立函数体模式，无 uDensityConfig UBO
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
      m_isStandaloneBody = true; // 独立函数体模式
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
      m_isStandaloneBody = true; // 独立函数体模式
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
