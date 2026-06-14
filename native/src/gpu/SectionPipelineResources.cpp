#include "gpu/SectionGpuExecutor.h"

#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include "gpu/ir_compiler.h"

namespace crust
{
  namespace gpu
  {
    using namespace generator;

    GpuResult SectionGpuExecutor::enableBlockGeneration()
    {
      if (!m_initialized)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Cannot enable block generation: not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      // 配置 Phase 3
      m_blockGenConfig.cellWidth = m_config.densityCellWidth;
      m_blockGenConfig.cellHeight = m_config.densityCellHeight;
      m_blockGenConfig.enableAquifer = m_config.enableAquifer;
      m_blockGenConfig.enableOreVein = m_config.enableOreVein;
      m_blockGenConfig.maxSections = m_layout.maxSectionsPerBatch;
      m_blockGenConfig.blocksPerSection = m_layout.blocksPerSection;
      m_blockGenConfig.densityInputBinding = WorldgenDescriptorBindings::Phase3::DENSITY_INPUT;
      m_blockGenConfig.blockOutputBinding = WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT;
      m_blockGenConfig.regionPoolBinding = WorldgenDescriptorBindings::Phase3::REGION_POOL;
      m_blockGenConfig.taskBinding = WorldgenDescriptorBindings::Phase3::TASKS;
      m_blockGenConfig.prefixSumBinding = WorldgenDescriptorBindings::Phase3::PREFIX_SUM;
      m_blockGenConfig.aquiferGridBinding = WorldgenDescriptorBindings::Phase3::AQUIFER_GRID;
      m_blockGenConfig.columnInfoBinding = WorldgenDescriptorBindings::Phase3::COLUMN_INFO;

      // Region Pool 是必需的 (Phase 3 只有 Region Cache 模式)
      if (m_regionPool == nullptr)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Region Pool not set, Phase 3 requires Region Pool");
        return GpuResult::ErrorInvalidParameter;
      }
      m_blockGenConfig.useAquiferRegionCache = true;
      // 关键修复: 从 Region Pool 获取自定义噪声数量
      m_blockGenConfig.regionCustomNoiseCount = m_regionPool->getCustomNoiseCount();

      // ========================================================================
      // 验证 IR 存在性
      // ========================================================================

      // 如果启用 Aquifer，验证 Aquifer IR 存在
      if (m_config.enableAquifer)
      {
        const char *aquiferNames[4] = {"barrier", "floodedness", "fluidSpread", "lava"};

        for (int i = 0; i < 4; i++)
        {
          bool hasIR = (m_aquiferNoiseIRs[i] != nullptr);
          if (!hasIR)
          {
            GPU_LOG_WARN("[SectionGpuExecutor] Aquifer noise '%s' has no IR, noise will return 0",
                         aquiferNames[i]);
          }
        }
      }

      // 如果启用 OreVein，验证 OreVein IR 存在
      if (m_config.enableOreVein)
      {
        const char *oreVeinNames[3] = {"veinToggle", "veinRidged", "veinGap"};

        for (int i = 0; i < 3; i++)
        {
          bool hasIR = (m_oreVeinNoiseIRs[i] != nullptr);
          if (!hasIR)
          {
            GPU_LOG_WARN("[SectionGpuExecutor] OreVein noise '%s' has no IR, noise will return 0",
                         oreVeinNames[i]);
          }
        }
      }

      // ========================================================================
      // 配置 Phase 3 噪聲索引
      // Phase3 (Aquifer/OreVein) 直接從 NoiseData 計算噪聲，不使用 Interpolated Cache
      // 因為 Phase3 IR 的網格與 Phase1/2 的插值網格不匹配
      // ========================================================================

      if (m_cacheAnalyzer)
      {
        const auto &cache2dResult = m_cacheAnalyzer->getCache2DResult();

        // --- 編譯 BarrierNoise IR ---
        // 使用 IRCacheAnalyzer 分析得到的 IR 和噪聲偏移量
        // IR 中已包含正確的 yScale=0.5，無需手動套用
        // 含水層 IR 不使用緩存 (m_inPhase2=false，跳過 Cache2D)
        if (m_config.enableAquifer)
        {
          const auto &irSet = m_cacheAnalyzer->getIRSet();
          const generator::DensityIR *barrierIR = irSet.get(IRType::BarrierNoise);
          uint32_t barrierNoiseOffset = cache2dResult.getNoiseOffset(IRType::BarrierNoise);

          if (barrierIR && !barrierIR->nodes.empty())
          {
            DensityIRCompiler barrierCompiler;
            IRCompileResult barrierResult = barrierCompiler.compileDensityFunctionBody(*barrierIR, barrierNoiseOffset);

            if (barrierResult.success)
            {
              // 重命名: computeDensity -> computeBarrierNoise
              std::string code = barrierResult.glslCode;
              size_t pos = code.find("float computeDensity(");
              if (pos != std::string::npos)
              {
                code.replace(pos, 21, "float computeBarrierNoise(");
              }
              m_blockGenConfig.compiledBarrierNoiseIR = code;

              GPU_LOG_INFO("[SectionGpuExecutor] Compiled BarrierNoise IR for Phase 3: %u nodes, offset=%u",
                           barrierResult.nodeCount, barrierNoiseOffset);
            }
            else
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Failed to compile BarrierNoise IR: %s",
                            barrierResult.errorMessage.c_str());
              return GpuResult::ErrorShaderCompileFailed;
            }
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] BarrierNoise IR not available from analyzer");
            return GpuResult::ErrorInvalidParameter;
          }
        }

        // --- OreVein 配置 ---
        // veinToggle 和 veinRidged 使用 Phase 2 多通道輸出
        // Phase 2 已計算完整 IR 樹 (per-block 精度)
        // Phase 3 直接讀取 per-block 值
        // veinGap 由 IR 編譯生成
        if (m_config.enableOreVein)
        {
          // 啟用 Phase 2 多通道輸出模式
          m_blockGenConfig.usePhase2VeinChannels = (m_densityOutputChannelCount >= 3);
          m_blockGenConfig.densityChannelCount = m_densityOutputChannelCount;

          // --- 編譯 VeinGap IR ---
          const auto &irSet = m_cacheAnalyzer->getIRSet();
          const generator::DensityIR *veinGapIR = irSet.get(IRType::VeinGap);
          uint32_t veinGapNoiseOffset = cache2dResult.getNoiseOffset(IRType::VeinGap);

          if (veinGapIR && !veinGapIR->nodes.empty())
          {
            DensityIRCompiler veinGapCompiler;
            IRCompileResult veinGapResult = veinGapCompiler.compileDensityFunctionBody(*veinGapIR, veinGapNoiseOffset);

            if (veinGapResult.success)
            {
              // 重命名: computeDensity -> computeVeinGap
              std::string code = veinGapResult.glslCode;
              size_t pos = code.find("float computeDensity(");
              if (pos != std::string::npos)
              {
                code.replace(pos, 21, "float computeVeinGap(");
              }
              m_blockGenConfig.compiledVeinGapIR = code;

              GPU_LOG_INFO("[SectionGpuExecutor] Compiled VeinGap IR for Phase 3: %u nodes, offset=%u",
                           veinGapResult.nodeCount, veinGapNoiseOffset);
            }
            else
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Failed to compile VeinGap IR: %s",
                            veinGapResult.errorMessage.c_str());
              return GpuResult::ErrorShaderCompileFailed;
            }
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] VeinGap IR not available from analyzer");
            return GpuResult::ErrorInvalidParameter;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] OreVein config:");
          GPU_LOG_INFO("  usePhase2VeinChannels: %s (channelCount=%u)",
                       m_blockGenConfig.usePhase2VeinChannels ? "true" : "false",
                       m_blockGenConfig.densityChannelCount);
          GPU_LOG_INFO("  veinGap: compiled from IR (offset=%u)", veinGapNoiseOffset);
        }

        // Note: Interpolated Cache 布局参数已移除
        // 當前架構中 Phase 3 不再使用 Phase 1 的 Interpolated Cache:
        // - Density 從 Phase 2 SSBO 讀取
        // - veinToggle/veinRidged 從 Phase 2 多通道輸出讀取
        // - BarrierNoise/VeinGap 由 IR 編譯生成
        // - 其他 Aquifer 噪聲已在 Phase 2.5 計算並存入 AquiferGridPoint
      }
      else
      {
        GPU_LOG_WARN("[SectionGpuExecutor] No cache analyzer, using default noise indices");
      }

      // 更新方块 ID 配置
      m_blockIds.seaLevel = m_config.seaLevel;
      m_blockIds.lavaLevel = m_config.lavaLevel;
      m_blockIds.minWorldY = m_config.minWorldY;
      m_blockIds.worldSeed = m_config.worldSeed;

      // ========================================================================
      // Phase 2.5: 初始化 Aquifer Grid 執行器
      // ========================================================================
      if (m_config.enableAquifer && m_cacheAnalyzer && !m_phase25Initialized)
      {
        m_aquiferGridExecutor = std::make_unique<AquiferGridGpuExecutor>();

        AquiferGridConfig aquiferConfig;
        aquiferConfig.minWorldY = m_config.minWorldY;
        aquiferConfig.maxWorldY = m_config.maxWorldY;
        aquiferConfig.seaLevel = m_config.seaLevel;
        aquiferConfig.lavaLevel = m_config.lavaLevel;
        aquiferConfig.maxColumnsPerBatch = m_layout.maxColumnsPerBatch;
        aquiferConfig.maxSectionsPerBatch = m_layout.maxSectionsPerBatch;
        aquiferConfig.taskSSBOBinding = WorldgenDescriptorBindings::Aquifer::TASKS;
        aquiferConfig.prefixSumSSBOBinding = WorldgenDescriptorBindings::Aquifer::PREFIX_SUM;
        aquiferConfig.outputSSBOBinding = WorldgenDescriptorBindings::Aquifer::OUTPUT;
        aquiferConfig.regionPoolBinding = WorldgenDescriptorBindings::Aquifer::REGION_POOL;
        aquiferConfig.noiseDataBinding = WorldgenDescriptorBindings::Aquifer::NOISE_DATA;
        aquiferConfig.columnInfoBinding = WorldgenDescriptorBindings::Aquifer::COLUMN_INFO;

        // 从 BlockGenBlockIds 获取 Aquifer positionalRandomFactory 种子
        aquiferConfig.factorySeedLoX = m_blockIds.factorySeedLoX;
        aquiferConfig.factorySeedLoY = m_blockIds.factorySeedLoY;
        aquiferConfig.factorySeedHiX = m_blockIds.factorySeedHiX;
        aquiferConfig.factorySeedHiY = m_blockIds.factorySeedHiY;

        GpuResult phase25Result = m_aquiferGridExecutor->initialize(
            aquiferConfig, *m_cacheAnalyzer, m_noiseDataSSBO, m_res->columnInfoSSBO, m_endIslandSSBO, m_regionPool);

        if (phase25Result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to initialize Phase 2.5 Aquifer Grid Executor");
          m_aquiferGridExecutor.reset();
        }
        else
        {
          m_phase25Initialized = true;
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2.5 Aquifer Grid Executor initialized");
        }
      }

      // ========================================================================
      // Phase 1.5: 初始化 Biome 執行器
      // ========================================================================
      if (m_config.enableBiomeOutput && m_cacheAnalyzer && !m_phase15Initialized)
      {
        const Cache2DAnalysisResult &cache2dResult = m_cacheAnalyzer->getCache2DResult();

        m_biomeGpuExecutor = std::make_unique<BiomeGpuExecutor>();

        BiomeGpuExecutorConfig biomeConfig;
        biomeConfig.minWorldY = m_config.minWorldY;
        biomeConfig.maxWorldY = m_config.maxWorldY;
        biomeConfig.seaLevel = m_config.seaLevel;
        biomeConfig.customNoiseCount = m_config.customCache2dCount;
        biomeConfig.bvhStackSize = 32;
        biomeConfig.bufferLayout = m_layout;

        // 獲取 Depth IR
        const DensityIR *depthIR = m_climateIRs[4]; // Depth IR index

        GpuResult phase15Result = m_biomeGpuExecutor->initialize(
            biomeConfig, depthIR, cache2dResult, m_biomeSearchTree);

        if (phase15Result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to initialize Phase 1.5 Biome Executor");
          m_biomeGpuExecutor.reset();
        }
        else
        {
          m_biomeGpuExecutor->setRegionCache2DPool(m_regionCache2dPool);
          m_phase15Initialized = true;
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1.5 Biome Executor initialized");
        }
      }

      // 创建 Phase 3 资源
      GpuResult result = createPhase3Resources();
      if (result != GpuResult::Success)
      {
        return result;
      }

      m_enableBlockGeneration = true;
      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 Block Generation enabled");
      return GpuResult::Success;
    }

    GpuResult SectionGpuExecutor::createPhase3Resources()
    {
      VkDevice device = VulkanCore::instance().getDevice();

      // Region Pool 检查 (Phase 3 必须使用 Region Cache)
      const bool useRegionCache = (m_regionPool != nullptr);
      if (!useRegionCache)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 requires Region Pool but it's not set");
        return GpuResult::ErrorInvalidParameter;
      }

      // Phase 3 需要完整的噪声计算能力，包括：
      // - Set 0: Phase 3 专用资源 (Density, Block输出, 缓存访问)
      // - Set 1: 与 Phase 1/2 共享的噪声数据 (NoiseData, SplineData 等)

      // ========================================================================
      // 创建 Phase 3 Set 0 Descriptor Set Layout (扁平化架構)
      // ========================================================================
      // Phase 3 Set 0 bindings:
      // binding 1: DensityBuffer (Phase 2 输出的 density 数据)
      // binding 2: BlockOutputBuffer (输出)
      // binding 3: RegionPool SSBO (Cache2D 数据)
      // binding 6: TaskBuffer SSBO (扁平化任務列表)
      // binding 7: PrefixSumBuffer SSBO (方塊數量前綴和)
      // binding 8: AquiferGridBuffer SSBO (Phase 2.5 Aquifer Grid)
      // binding 9: ColumnInfoBuffer SSBO (共享 RegionSlotParams)

      std::vector<VkDescriptorSetLayoutBinding> phase3Set0Bindings = {
          // binding 1: DensityBuffer
          {WorldgenDescriptorBindings::Phase3::DENSITY_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 2: BlockOutputBuffer
          {WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 3: RegionPool SSBO
          {WorldgenDescriptorBindings::Phase3::REGION_POOL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 6: TaskBuffer SSBO (扁平化任務)
          {WorldgenDescriptorBindings::Phase3::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 7: PrefixSumBuffer SSBO (前綴和)
          {WorldgenDescriptorBindings::Phase3::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 8: AquiferGridBuffer SSBO (Phase 2.5)
          {WorldgenDescriptorBindings::Phase3::AQUIFER_GRID, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 9: ColumnInfoBuffer SSBO (共享 RegionSlotParams)
          {WorldgenDescriptorBindings::Phase3::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      };

      VkDescriptorSetLayoutCreateInfo set0LayoutInfo = {};
      set0LayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set0LayoutInfo.bindingCount = static_cast<uint32_t>(phase3Set0Bindings.size());
      set0LayoutInfo.pBindings = phase3Set0Bindings.data();

      if (vkCreateDescriptorSetLayout(device, &set0LayoutInfo, nullptr, &m_phase3SetLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Set 0 layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 创建 Phase 3 Pipeline Layout (使用两个 Set: Set0 + Set1)
      // ========================================================================
      // Set 1 使用与 Phase 1/2 相同的 m_set1Layout
      // 扁平化架構: 無 Push Constants, taskCount 從 PrefixSum SSBO 讀取

      VkDescriptorSetLayout phase3Layouts[] = {m_phase3SetLayout, m_set1Layout};

      VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
      pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      pipelineLayoutInfo.setLayoutCount = 2; // Set 0 + Set 1
      pipelineLayoutInfo.pSetLayouts = phase3Layouts;
      pipelineLayoutInfo.pushConstantRangeCount = 0; // 無 Push Constants
      pipelineLayoutInfo.pPushConstantRanges = nullptr;

      if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_phase3PipelineLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 配置 Phase 3 Shader 构建 (使用模板 + define 注入)
      // ========================================================================

      WorldgenShaderBuildDescriptor phase3Desc;
      phase3Desc.shaderName = "worldgen.phase3.block";
      phase3Desc.rootSourceName = "worldgen/phase3_block.comp.glsl.in";
      phase3Desc.shaderType = ShaderType::Compute;
      phase3Desc.entryPoint = "main";
      phase3Desc.dumpGlsl = true;
      phase3Desc.dumpGlslPath = "phase3_block_gen_shader.glsl";
      phase3Desc.preprocessOptions.emitLineMarkers = false;

      // 注册 BarrierNoise IR (动态编译)
      if (m_blockGenConfig.enableAquifer && !m_blockGenConfig.compiledBarrierNoiseIR.empty())
      {
        phase3Desc.virtualSource(
            "worldgen/generated/barrier_noise.glsl",
            m_blockGenConfig.compiledBarrierNoiseIR,
            "generated:barrier_noise_ir");
      }
      else
      {
        phase3Desc.virtualSource(
            "worldgen/generated/barrier_noise.glsl", "", "generated:barrier_noise_empty");
      }

      // 注册 VeinGap IR (动态编译)
      if (m_blockGenConfig.enableOreVein && !m_blockGenConfig.compiledVeinGapIR.empty())
      {
        phase3Desc.virtualSource(
            "worldgen/generated/vein_gap.glsl",
            m_blockGenConfig.compiledVeinGapIR,
            "generated:vein_gap_ir");
      }
      else
      {
        phase3Desc.virtualSource(
            "worldgen/generated/vein_gap.glsl", "", "generated:vein_gap_empty");
      }

      // 设置模板参数 (通过 ${VAR} 注入)
      auto &defs = phase3Desc.preprocessOptions.defines;
      // Block IDs
      defs["BLOCK_ID_AIR"] = std::to_string(m_blockIds.air) + "u";
      defs["BLOCK_ID_STONE"] = std::to_string(m_blockIds.stone) + "u";
      defs["BLOCK_ID_BEDROCK"] = std::to_string(m_blockIds.bedrock) + "u";
      defs["BLOCK_ID_WATER"] = std::to_string(m_blockIds.water) + "u";
      defs["BLOCK_ID_LAVA"] = std::to_string(m_blockIds.lava) + "u";
      defs["BLOCK_ID_COPPER_ORE"] = std::to_string(m_blockIds.copperOre) + "u";
      defs["BLOCK_ID_RAW_COPPER"] = std::to_string(m_blockIds.rawCopperBlock) + "u";
      defs["BLOCK_ID_GRANITE"] = std::to_string(m_blockIds.granite) + "u";
      defs["BLOCK_ID_DEEPSLATE_IRON_ORE"] = std::to_string(m_blockIds.deepslateIronOre) + "u";
      defs["BLOCK_ID_RAW_IRON"] = std::to_string(m_blockIds.rawIronBlock) + "u";
      defs["BLOCK_ID_TUFF"] = std::to_string(m_blockIds.tuff) + "u";
      // Sea/Lava/MinY/WorldSeed
      defs["BLOCK_GEN_SEA_LEVEL"] = std::to_string(m_blockIds.seaLevel);
      defs["BLOCK_GEN_LAVA_LEVEL"] = std::to_string(m_blockIds.lavaLevel);
      defs["BLOCK_GEN_MIN_WORLD_Y"] = std::to_string(m_blockIds.minWorldY);
      defs["BLOCK_GEN_WORLD_SEED"] = std::to_string(m_blockIds.worldSeed) + "u";
      // Aquifer factory seeds
      defs["AQUIFER_FACTORY_SEED_LO_X"] = std::to_string(m_blockIds.factorySeedLoX) + "u";
      defs["AQUIFER_FACTORY_SEED_LO_Y"] = std::to_string(m_blockIds.factorySeedLoY) + "u";
      defs["AQUIFER_FACTORY_SEED_HI_X"] = std::to_string(m_blockIds.factorySeedHiX) + "u";
      defs["AQUIFER_FACTORY_SEED_HI_Y"] = std::to_string(m_blockIds.factorySeedHiY) + "u";
      // OreVein factory seeds
      defs["ORE_VEIN_FACTORY_SEED_LO_X"] = std::to_string(m_blockIds.oreFactorySeedLoX) + "u";
      defs["ORE_VEIN_FACTORY_SEED_LO_Y"] = std::to_string(m_blockIds.oreFactorySeedLoY) + "u";
      defs["ORE_VEIN_FACTORY_SEED_HI_X"] = std::to_string(m_blockIds.oreFactorySeedHiX) + "u";
      defs["ORE_VEIN_FACTORY_SEED_HI_Y"] = std::to_string(m_blockIds.oreFactorySeedHiY) + "u";
      // Config constants
      defs["CELL_WIDTH"] = std::to_string(m_blockGenConfig.cellWidth) + "u";
      defs["CELL_HEIGHT"] = std::to_string(m_blockGenConfig.cellHeight) + "u";
      defs["BLOCKS_PER_SECTION"] = std::to_string(m_blockGenConfig.blocksPerSection) + "u";
      defs["NOISE_MIN_Y"] = std::to_string(m_blockGenConfig.minWorldY);
      defs["NOISE_HEIGHT"] = std::to_string(m_blockGenConfig.worldHeight);
      defs["NOISE_CELL_HEIGHT"] = std::to_string(m_blockGenConfig.cellHeight);
      // Region cache
      {
        RegionCache2DConfig rc = m_blockGenConfig.toRegionConfig();
        defs["CUSTOM_NOISE_COUNT"] = std::to_string(rc.customNoiseCount);
        defs["CACHE2D_SLOT_SIZE_UINTS"] = std::to_string(rc.slotSizeBytes() / sizeof(uint32_t));
        defs["REGION_SKIP_SAMPLING_Y_OFFSET_UINTS"] = std::to_string(rc.skipSamplingYOffsetBytes() / sizeof(uint32_t));
        defs["REGION_POOL_BINDING"] = std::to_string(rc.regionPoolBinding);
      }
      // Bindings
      defs["DENSITY_INPUT_BINDING"] = std::to_string(m_blockGenConfig.densityInputBinding);
      defs["BLOCK_OUTPUT_BINDING"] = std::to_string(m_blockGenConfig.blockOutputBinding);
      defs["TASK_BINDING"] = std::to_string(m_blockGenConfig.taskBinding);
      defs["PREFIX_SUM_BINDING"] = std::to_string(m_blockGenConfig.prefixSumBinding);
      defs["COLUMN_INFO_BINDING"] = std::to_string(m_blockGenConfig.columnInfoBinding);
      defs["AQUIFER_GRID_BINDING"] = std::to_string(m_blockGenConfig.aquiferGridBinding);
      // Flags
      defs["ENABLE_AQUIFER"] = m_blockGenConfig.enableAquifer ? "1" : "0";
      defs["ENABLE_ORE_VEIN"] = m_blockGenConfig.enableOreVein ? "1" : "0";
      defs["MAX_SECTIONS"] = std::to_string(m_blockGenConfig.maxSections) + "u";
      // Task size
      {
        uint32_t pts = m_blockGenConfig.blocksPerSection;
        uint32_t shift = 0;
        while (pts > 1) { pts >>= 1; shift++; }
        defs["POINTS_PER_TASK"] = std::to_string(m_blockGenConfig.blocksPerSection) + "u";
        defs["POINTS_PER_TASK_SHIFT"] = std::to_string(shift) + "u";
      }

      ShaderBuilder shaderBuilder;
      ShaderBuildResult phase3Build = shaderBuilder.build(makeWorldgenShaderBuildRequest(phase3Desc));
      if (!phase3Build.success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 shader build failed: {}",
                      phase3Build.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 shader code (%zu bytes):\n%s",
                    phase3Build.glslCode.size(), phase3Build.glslCode.substr(0, 500).c_str());
      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 shader built: glslHash={}, spirvHash={}, spirvBytes={}",
                   phase3Build.glslHash.c_str(),
                   phase3Build.spirvHash.c_str(),
                   phase3Build.spirvCode.size() * sizeof(uint32_t));

      // 创建 Shader Module
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = phase3Build.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = phase3Build.spirvCode.data();

      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_phase3ShaderModule) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 shader module");
        return GpuResult::ErrorShaderCompileFailed;
      }

      // ========================================================================
      // 创建 Phase 3 Pipeline (使用 Phase 3 专用 Layout)
      // ========================================================================

      VkComputePipelineCreateInfo pipelineInfo = {};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      pipelineInfo.stage.module = m_phase3ShaderModule;
      pipelineInfo.stage.pName = "main";
      pipelineInfo.layout = m_phase3PipelineLayout; // 使用 Phase 3 专用 Layout

      if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                   nullptr, &m_phase3Pipeline) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 pipeline");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 创建 Block 输出 SSBO (可读回，用于复制到 outputBuffer)
      // ========================================================================

      // 打包布局: 每个 uint32 存储 2 个 block ID
      //   - 低 16 位: blockId[2n]
      //   - 高 16 位: blockId[2n+1]
      // 每个 section 有 4096 blocks，打包后需要 2048 个 uint32
      size_t blockSsboSize = m_layout.blockOutputBytes;

      // 使用 Readback Buffer (Host Visible + Host Cached)
      GpuResult bufferResult = ResourceSystem::instance().createReadbackBuffer(
          blockSsboSize,
          &m_res->blockOutputSSBO);

      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Block output SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // ========================================================================
      // 创建 Phase 3 扁平化架構 SSBO
      // ========================================================================

      // Task SSBO: SectionBlockTask[maxSections]
      // 注意: 需要 HostVisible 才能從 CPU 上傳數據
      size_t taskSsboSize = m_layout.phase3TaskBytes;
      bufferResult = ResourceSystem::instance().createBuffer(
          taskSsboSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_res->phase3TaskSSBO);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Task SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // PrefixSum SSBO: { taskCount, totalBlocks, prefixSum[maxSections + 1] }
      // 頭部 2 個 uint32 + 前綴和數組
      // 注意: 需要 HostVisible 才能從 CPU 上傳數據
      size_t prefixSumSsboSize = m_layout.phase3PrefixSumBytes;
      bufferResult = ResourceSystem::instance().createBuffer(
          prefixSumSsboSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_res->phase3PrefixSumSSBO);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 PrefixSum SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // Indirect Dispatch Buffer: VkDispatchIndirectCommand (12 bytes)
      size_t indirectBufferSize = sizeof(VkDispatchIndirectCommand);
      bufferResult = ResourceSystem::instance().createIndirectBuffer(
          indirectBufferSize, &m_res->phase3IndirectBuffer);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Indirect Buffer");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 扁平化 SSBO 創建: Task={}KB, PrefixSum={}KB, Indirect={}B",
                   taskSsboSize / 1024, prefixSumSsboSize / 1024, indirectBufferSize);

      // 注意: 舊的 Region Params UBO (SectionRegionParamsGPU[]) 已移除
      // Phase 3 現在使用扁平化 Task 結構 (SectionBlockTask)，其中包含 RegionSlotParams

      // ========================================================================
      // 分配 Phase 3 Descriptor Set (只有 Set 0，Set 1 与 Phase 1/2 共享)
      // ========================================================================

      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_phase3SetLayout;

      if (vkAllocateDescriptorSets(device, &allocInfo, &m_res->phase3Descriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to allocate Phase 3 descriptor set");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // ========================================================================
      // 更新 Phase 3 Set 0 Descriptor 绑定
      // ========================================================================
      // Set 0 bindings:
      // binding 0: SectionParams UBO
      // binding 1: DensityBuffer
      // binding 2: BlockOutputBuffer
      // binding 3: RegionPool SSBO
      // binding 4: (已移除 - Interpolated Cache SSBO)
      // binding 5: (已移除 - CacheAllInCell SSBO)
      // binding 8: AquiferGridBuffer SSBO (Phase 2.5)

      std::vector<VkWriteDescriptorSet> writes;
      std::vector<VkDescriptorBufferInfo> bufferInfos;
      bufferInfos.reserve(9); // bindings 0-8

      // 注意: binding 0 (舊的 Region Params UBO) 已移除
      // Phase 3 現在使用 binding 6 的 Task SSBO (SectionBlockTask)，其中包含 RegionSlotParams

      // binding 1: DensityBuffer (来自 Phase 2 的 DensityOutput SSBO)
      if (m_res->densityOutputSSBO.isValid())
      {
        bufferInfos.push_back({m_res->densityOutputSSBO.buffer, 0, m_res->densityOutputSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::DENSITY_INPUT;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }
      else
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Density output SSBO not available for Phase 3");
      }

      // binding 2: BlockOutputBuffer
      bufferInfos.push_back({m_res->blockOutputSSBO.buffer, 0, m_res->blockOutputSSBO.size});
      {
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 3: RegionPool SSBO
      if (m_regionPool != nullptr)
      {
        VkBuffer regionPoolBuffer = m_regionPool->getBuffer();
        VkDeviceSize regionPoolSize = m_regionPool->getBufferSize();

        if (regionPoolBuffer != VK_NULL_HANDLE)
        {
          bufferInfos.push_back({regionPoolBuffer, 0, regionPoolSize});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_res->phase3Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase3::REGION_POOL;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }
        else
        {
          GPU_LOG_WARN("[SectionGpuExecutor] Region Pool buffer not available");
        }
      }

      // Note: binding 4 (Interpolated Cache) 和 binding 5 (CacheAllInCell) 已移除
      // 當前架構中 Phase 3 不再使用 Phase 1 的 Interpolated Cache:
      // - Density 從 Phase 2 SSBO (binding 1) 讀取
      // - veinToggle/veinRidged 從 Phase 2 多通道輸出讀取
      // - Aquifer 噪聲直接計算
      // 保留 binding 4/5 的描述符佈局定義以維持向後兼容性，但不再綁定實際緩衝區

      // binding 6: TaskBuffer SSBO (扁平化任務)
      if (m_res->phase3TaskSSBO.isValid())
      {
        bufferInfos.push_back({m_res->phase3TaskSSBO.buffer, 0, m_res->phase3TaskSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::TASKS;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 7: PrefixSumBuffer SSBO (前綴和)
      if (m_res->phase3PrefixSumSSBO.isValid())
      {
        bufferInfos.push_back({m_res->phase3PrefixSumSSBO.buffer, 0, m_res->phase3PrefixSumSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::PREFIX_SUM;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 8: AquiferGridBuffer SSBO (Phase 2.5 Aquifer Grid)
      if (m_phase25Initialized && m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
      {
        const GpuBuffer &aquiferGridSSBO = m_aquiferGridExecutor->getOutputSSBO();

        if (aquiferGridSSBO.isValid())
        {
          bufferInfos.push_back({aquiferGridSSBO.buffer, 0, aquiferGridSSBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_res->phase3Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase3::AQUIFER_GRID;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 binding 8: AquiferGridBuffer ({} KB)",
                        aquiferGridSSBO.size / 1024);
        }
        else
        {
          GPU_LOG_WARN("[SectionGpuExecutor] AquiferGrid SSBO not available for Phase 3 binding 8");
        }
      }
      else
      {
        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 2.5 not initialized, skipping AquiferGrid binding");
      }

      // binding 9: ColumnInfoBuffer SSBO (共享 RegionSlotParams)
      if (m_res->columnInfoSSBO.isValid())
      {
        bufferInfos.push_back({m_res->columnInfoSSBO.buffer, 0, m_res->columnInfoSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::COLUMN_INFO;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 binding 9: ColumnInfoBuffer ({} KB)",
                      m_res->columnInfoSSBO.size / 1024);
      }

      if (!writes.empty())
      {
        vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                               writes.data(), 0, nullptr);
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 resources created (扁平化架構):");
      GPU_LOG_INFO("  - Block output SSBO: {} KB ({} sections × {} × uint16)",
                   blockSsboSize / 1024, m_blockGenConfig.maxSections, m_layout.blocksPerSection);
      GPU_LOG_INFO("  - Task SSBO: {} KB, PrefixSum SSBO: {} KB",
                   m_res->phase3TaskSSBO.size / 1024, m_res->phase3PrefixSumSSBO.size / 1024);
      // Note: Interpolated Cache 和 CacheAllInCell 已不再使用

      return GpuResult::Success;
    }

    // ============================================================================
    // 三重緩衝 (Triple Buffering) 實現
    // ============================================================================


  } // namespace gpu
} // namespace crust
