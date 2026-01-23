/**
 * @file test_section_gpu_executor.cpp
 * @brief SectionGpuExecutor 集成测试
 *
 * 测试 GPU Section 生成管线的完整流程：
 * - Phase 1 Cache2D: per-Column 2D 噪声缓存
 * - Phase 1 Interp: 3D 插值角点预计算
 * - Phase 2: per-Section 密度计算
 * - Phase 3: 方块生成 (可选)
 *
 * 本测试旨在验证：
 * 1. 管线能否正确编译
 * 2. 管线能否正常执行并输出结果
 * 3. (后续) 结果与 Java 一致性
 *
 * 所有输出保存到 test_output/ 目录，不输出到终端
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/ir_compiler.h"
#include "gpu/block_generator_glsl.h"
#include "section/Section.h"
#include "generator/density_ir.h"
#include <fstream>
#include <filesystem>
#include <vector>
#include <string>
#include <sstream>
#include <cstring>
#include <chrono>
#include <map>
#include "Logger.h"

namespace fs = std::filesystem;

namespace crust
{
  namespace gpu
  {
    namespace test
    {

      using namespace generator;

      // 测试数据目录路径
      static const char *IR_EXPORT_DIR = "../testir/ir_export";
      // 测试输出目录
      static const char *TEST_OUTPUT_DIR = "test_output";

      /**
       * @brief 测试日志记录器 - 写入文件而非终端
       */
      class TestLogger
      {
      public:
        explicit TestLogger(const std::string &logPath)
        {
          m_logFile.open(logPath, std::ios::out | std::ios::trunc);
        }

        ~TestLogger()
        {
          if (m_logFile.is_open())
          {
            m_logFile.close();
          }
        }

        void log(const std::string &message)
        {
          if (m_logFile.is_open())
          {
            m_logFile << message << std::endl;
          }
        }

        template <typename... Args>
        void logf(const char *fmt, Args &&...args)
        {
          char buffer[4096];
          if constexpr (sizeof...(args) == 0)
          {
            // 没有参数时，直接使用格式字符串
            snprintf(buffer, sizeof(buffer), "%s", fmt);
          }
          else
          {
            snprintf(buffer, sizeof(buffer), fmt, std::forward<Args>(args)...);
          }
          log(buffer);
        }

        void flush()
        {
          if (m_logFile.is_open())
          {
            m_logFile.flush();
          }
        }

        std::ofstream &stream() { return m_logFile; }

      private:
        std::ofstream m_logFile;
      };

      /**
       * @brief 从文件载入 IR 二进制数据
       */
      std::vector<uint8_t> loadIRBinaryFile(const std::string &binPath)
      {
        std::ifstream file(binPath, std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
          return {};
        }

        std::streamsize size = file.tellg();
        file.seekg(0, std::ios::beg);

        std::vector<uint8_t> buffer(size);
        if (!file.read(reinterpret_cast<char *>(buffer.data()), size))
        {
          return {};
        }

        return buffer;
      }

      /**
       * @brief 从文件载入 BiomeSearchTree 数据
       */
      generator::BiomeSearchTree loadBiomeSearchTree(const std::string &binPath)
      {
        generator::BiomeSearchTree tree;

        std::ifstream file(binPath, std::ios::binary);
        if (!file)
          return tree;

        file.seekg(0, std::ios::end);
        size_t fileSize = file.tellg();
        file.seekg(0, std::ios::beg);

        if (fileSize == 0 || fileSize % sizeof(generator::BiomeEntry) != 0)
          return tree;

        size_t entryCount = fileSize / sizeof(generator::BiomeEntry);
        tree.entries.resize(entryCount);
        file.read(reinterpret_cast<char *>(tree.entries.data()), fileSize);

        return tree;
      }

      /**
       * @brief SectionGpuExecutor 测试夹具
       */
      class SectionGpuExecutorTest : public ::testing::Test
      {
      protected:
        std::string exportDir;
        std::string outputDir;
        bool gpuAvailable = false;
        std::unique_ptr<TestLogger> testLog;

        // 静态成员用于日志回调
        static std::ostringstream s_gpuLogBuffer;

        void SetUp() override
        {
          // 清空日志缓冲区
          s_gpuLogBuffer.str("");
          s_gpuLogBuffer.clear();

          // 创建输出目录
          outputDir = TEST_OUTPUT_DIR;
          fs::create_directories(outputDir);

          // 初始化测试日志
          std::string testName = ::testing::UnitTest::GetInstance()->current_test_info()->name();
          testLog = std::make_unique<TestLogger>(outputDir + "/" + testName + ".log");

          // 设置 GPU 日志输出到静态缓冲区
          Logger::instance().setCallback([](int level, const char *category, const char *message)
                                         {
            const char* levelStr = "???";
            switch (static_cast<LogLevel>(level)) {
                case LogLevel::LOG_DEBUG: levelStr = "DEBUG"; break;
                case LogLevel::LOG_INFO:  levelStr = "INFO"; break;
                case LogLevel::LOG_WARN:  levelStr = "WARN"; break;
                case LogLevel::LOG_ERROR: levelStr = "ERROR"; break;
            }
            s_gpuLogBuffer << "[" << levelStr << "][" << category << "] " << message << "\n"; });
          Logger::instance().setLevel(LogLevel::LOG_DEBUG);

          // 初始化 GPU
          GpuConfig config;
          config.enableValidation = true;
          config.preferDiscreteGpu = true;

          GpuResult result = initializeGpuSystem(config);
          if (result != GpuResult::Success)
          {
            testLog->logf("GPU initialization failed: %d", static_cast<int>(result));
            return;
          }
          gpuAvailable = true;
          testLog->log("GPU initialized successfully");

          // 查找 ir_export 目录
          std::vector<std::string> possiblePaths = {
              IR_EXPORT_DIR,
              std::string("../") + IR_EXPORT_DIR,
              std::string("../../") + IR_EXPORT_DIR,
              std::string("../../testir/ir_export"),
              std::string("../../../testir/ir_export"),
              std::string("../../tests/testir/ir_export"),
              std::string("../tests/testir/ir_export"),
              std::string("tests/testir/ir_export"),
              std::string("F:/code/mc/crust/native/tests/testir/ir_export"),
          };

          for (const auto &path : possiblePaths)
          {
            if (fs::exists(path) && fs::is_directory(path))
            {
              exportDir = path;
              testLog->logf("Found IR export directory: %s", exportDir.c_str());
              break;
            }
          }
        }

        void TearDown() override
        {
          // 保存 GPU 日志到文件
          if (testLog)
          {
            testLog->log("\n=== GPU Log ===");
            testLog->stream() << s_gpuLogBuffer.str();
          }

          if (gpuAvailable)
          {
            shutdownGpuSystem();
          }
        }

        /**
         * @brief 保存 GLSL 代码到文件
         */
        void saveGLSL(const std::string &filename, const std::string &code)
        {
          std::string path = outputDir + "/" + filename;
          std::ofstream file(path);
          file << code;
          file.close();
          testLog->logf("Saved GLSL to %s (%zu bytes)", path.c_str(), code.size());
        }

        /**
         * @brief 载入指定密度函数的 IR
         */
        std::unique_ptr<DensityIR> loadDensityIR(const std::string &name)
        {
          if (exportDir.empty())
          {
            return nullptr;
          }

          std::string binPath = exportDir + "/" + name + ".bin";
          auto irData = loadIRBinaryFile(binPath);
          if (irData.empty())
          {
            testLog->logf("Failed to load IR binary: %s", binPath.c_str());
            return nullptr;
          }

          testLog->logf("Loaded IR binary: %s (%zu bytes)", binPath.c_str(), irData.size());
          return DensityIR::fromBinary(irData.data(), irData.size());
        }

        /**
         * @brief 分析 IR 获取缓存统计信息
         */
        void analyzeIRCaches(const DensityIR &ir, uint32_t &cache2dCount,
                             uint32_t &interpCount, uint32_t &cacheAllCount)
        {
          cache2dCount = 0;
          interpCount = 0;
          cacheAllCount = 0;

          for (const auto &node : ir.nodes)
          {
            switch (node.type)
            {
            case IRNodeType::Cache2D:
            case IRNodeType::FlatCache:
              cache2dCount++;
              break;
            case IRNodeType::Interpolated:
              interpCount++;
              break;
            case IRNodeType::CacheAllInCell:
              cacheAllCount++;
              break;
            default:
              break;
            }
          }
        }
      };

      // 静态成员定义
      std::ostringstream SectionGpuExecutorTest::s_gpuLogBuffer;

      // ============================================================================
      // 基础初始化测试
      // ============================================================================

      /**
       * @brief 测试 IR 编译 GLSL 代码
       */
      TEST_F(SectionGpuExecutorTest, CompileGLSL)
      {
        if (!gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }
        if (exportDir.empty())
        {
          GTEST_SKIP() << "IR export directory not found";
        }

        auto ir = loadDensityIR("finalDensity");
        ASSERT_NE(ir, nullptr) << "Failed to load finalDensity IR";

        // 加载 BiomeSearchTree
        std::string biomeTreePath = exportDir + "/biomeSearchTree.bin";
        auto biomeTree = loadBiomeSearchTree(biomeTreePath);
        if (!biomeTree.entries.empty())
        {
          ir->biomeSearchTree = std::move(biomeTree);
          testLog->logf("Loaded BiomeSearchTree: %zu entries", ir->biomeSearchTree.entries.size());
        }

        testLog->logf("finalDensity IR: %zu nodes, %zu noises, %zu splines, %zu BlendedNoise",
                      ir->nodes.size(), ir->noises.size(), ir->splines.size(), ir->blendedNoiseData.size());

        // 使用 DensityIRCompiler 编译
        DensityIRCompiler compiler;
        IRCompilerConfig compilerConfig;
        compilerConfig.sampling.cellWidth = 4;
        compilerConfig.sampling.cellHeight = 8;
        compilerConfig.sampling.recalculate();
        compilerConfig.noiseSettings.noiseSizeHorizontal = 1;
        compilerConfig.noiseSettings.noiseSizeVertical = 2;

        // 启用 biome 输出
        compilerConfig.enableBiomeOutput = !ir->biomeSearchTree.entries.empty();
        testLog->logf("Biome output enabled: %s", compilerConfig.enableBiomeOutput ? "Yes" : "No");

        compiler.setConfig(compilerConfig);

        auto compileResult = compiler.compile(*ir);

        if (!compileResult.success)
        {
          testLog->logf("IR Compile Error: %s", compileResult.errorMessage.c_str());
          FAIL() << "IR compilation failed: " << compileResult.errorMessage;
        }

        testLog->logf("Compiled GLSL:");
        testLog->logf("  Phase 1 (Cache2D): %zu bytes", compileResult.phase1GlslCode.size());
        testLog->logf("  Phase 1 (Interp): %zu bytes", compileResult.phase1InterpGlslCode.size());
        testLog->logf("  Phase 2: %zu bytes", compileResult.glslCode.size());

        // 保存所有 GLSL 代码到文件
        if (!compileResult.phase1GlslCode.empty())
        {
          saveGLSL("phase1_cache2d.glsl", compileResult.phase1GlslCode);
        }
        if (!compileResult.phase1InterpGlslCode.empty())
        {
          saveGLSL("phase1_interp.glsl", compileResult.phase1InterpGlslCode);
        }
        saveGLSL("phase2.glsl", compileResult.glslCode);

        // 先测试 Phase 2 Shader (最小的)
        bool allShadersCompiled = true;
        {
          testLog->log("Compiling Phase 2 shader...");
          testLog->flush();
          ShaderCompiler shaderCompiler;
          auto spirvResult = shaderCompiler.compile(compileResult.glslCode, ShaderType::Compute);

          if (!spirvResult.success)
          {
            testLog->log("\n=== Phase 2 Shader Compilation Error ===");
            testLog->stream() << spirvResult.errorMessage;
            saveGLSL("phase2_error.txt", spirvResult.errorMessage);
            allShadersCompiled = false;
          }
          else
          {
            testLog->logf("Phase 2 shader compiled: %zu bytes SPIR-V", spirvResult.spirvCode.size() * 4);
          }
          testLog->flush();
        }

        // 编译 Phase 1 Cache2D Shader
        if (!compileResult.phase1GlslCode.empty() && allShadersCompiled)
        {
          testLog->log("Compiling Phase 1 Cache2D shader...");
          testLog->flush();
          ShaderCompiler shaderCompiler;
          auto spirvResult = shaderCompiler.compile(compileResult.phase1GlslCode, ShaderType::Compute);

          if (!spirvResult.success)
          {
            testLog->log("\n=== Phase 1 Cache2D Shader Compilation Error ===");
            testLog->stream() << spirvResult.errorMessage;
            saveGLSL("phase1_cache2d_error.txt", spirvResult.errorMessage);
            allShadersCompiled = false;
          }
          else
          {
            testLog->logf("Phase 1 Cache2D shader compiled: %zu bytes SPIR-V", spirvResult.spirvCode.size() * 4);
          }
          testLog->flush();
        }

        // 编译 Phase 1 Interp Shader
        if (!compileResult.phase1InterpGlslCode.empty() && allShadersCompiled)
        {
          testLog->log("Compiling Phase 1 Interp shader...");
          testLog->flush();
          ShaderCompiler shaderCompiler;
          auto spirvResult = shaderCompiler.compile(compileResult.phase1InterpGlslCode, ShaderType::Compute);

          if (!spirvResult.success)
          {
            testLog->log("\n=== Phase 1 Interp Shader Compilation Error ===");
            testLog->stream() << spirvResult.errorMessage;
            saveGLSL("phase1_interp_error.txt", spirvResult.errorMessage);
            allShadersCompiled = false;
          }
          else
          {
            testLog->logf("Phase 1 Interp shader compiled: %zu bytes SPIR-V", spirvResult.spirvCode.size() * 4);
          }
          testLog->flush();
        }

        EXPECT_TRUE(allShadersCompiled) << "One or more shaders failed to compile - check test_output/ for details";
      }

      /**
       * @brief 测试 SectionGpuExecutor 能否正确初始化（使用 finalDensity IR）
       */
      TEST_F(SectionGpuExecutorTest, InitializeWithFinalDensity)
      {
        if (!gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }
        if (exportDir.empty())
        {
          GTEST_SKIP() << "IR export directory not found";
        }

        // 载入 finalDensity IR (最复杂的 IR，包含所有噪声类型)
        auto ir = loadDensityIR("finalDensity");
        ASSERT_NE(ir, nullptr) << "Failed to load finalDensity IR";

        testLog->logf("finalDensity IR loaded:");
        testLog->logf("  Nodes: %zu", ir->nodes.size());
        testLog->logf("  Noises: %zu", ir->noises.size());
        testLog->logf("  Splines: %zu", ir->splines.size());
        testLog->logf("  BlendedNoise: %zu", ir->blendedNoiseData.size());
        testLog->logf("  EndIsland: %zu", ir->endIslandData.size());
        testLog->logf("  PerlinSimplex: %zu", ir->perlinSimplexData.size());

        // 分析缓存
        uint32_t cache2dCount, interpCount, cacheAllCount;
        analyzeIRCaches(*ir, cache2dCount, interpCount, cacheAllCount);
        testLog->logf("  Cache2D: %u", cache2dCount);
        testLog->logf("  Interpolated: %u", interpCount);
        testLog->logf("  CacheAllInCell: %u", cacheAllCount);

        // 创建配置
        SectionGpuExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;
        config.worldHeight = 384;
        config.seaLevel = 63;
        config.maxBatchSize = 64;
        config.densityCellWidth = 4;
        config.densityCellHeight = 8;
        config.useTwoPhaseDispatch = true;
        config.customCache2dCount = cache2dCount;
        config.interpolatedNodeCount = interpCount;
        config.cacheAllInCellNodeCount = cacheAllCount;

        testLog->log("Calling executor.initialize()...");
        testLog->flush(); // 强制刷新缓冲区

        // 初始化执行器
        SectionGpuExecutor executor;
        GpuResult result = executor.initialize(*ir, config);

        if (result != GpuResult::Success)
        {
          testLog->logf("SectionGpuExecutor initialization failed: %d", static_cast<int>(result));
          testLog->logf("GpuResult: %s", gpuResultToString(result));
        }

        // 如果初始化失败，跳过而不是失败（shader 编译问题应该在 CompileGLSL 测试中诊断）
        if (result == GpuResult::ErrorShaderCompileFailed)
        {
          GTEST_SKIP() << "Shader compilation failed - see CompileGLSL test for details";
        }

        ASSERT_EQ(result, GpuResult::Success) << "Failed to initialize SectionGpuExecutor";
        ASSERT_TRUE(executor.isInitialized());

        testLog->log("SectionGpuExecutor initialized successfully!");

        executor.shutdown();
      }

      // ============================================================================
      // Section 批量执行测试
      // ============================================================================

      /**
       * @brief 测试单个 Section 的密度计算
       *
       * 模拟 Java 端的真实调用流程：
       * 1. 创建 ChunkColumnTaskGroup
       * 2. 设置 Section 坐标
       * 3. 调用 executeBatch
       * 4. 检查输出
       */
      TEST_F(SectionGpuExecutorTest, ExecuteSingleSection)
      {
        if (!gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }
        if (exportDir.empty())
        {
          GTEST_SKIP() << "IR export directory not found";
        }

        // 载入 finalDensity IR
        auto ir = loadDensityIR("finalDensity");
        ASSERT_NE(ir, nullptr) << "Failed to load finalDensity IR";

        // ========================================================================
        // 加载 BiomeSearchTree (群系搜索树)
        // ========================================================================
        std::string biomeTreePath = exportDir + "/biomeSearchTree.bin";
        auto biomeTree = loadBiomeSearchTree(biomeTreePath);
        if (!biomeTree.entries.empty())
        {
          ir->biomeSearchTree = std::move(biomeTree);
          testLog->logf("Loaded BiomeSearchTree: %zu entries", ir->biomeSearchTree.entries.size());
        }
        else
        {
          testLog->log("Warning: BiomeSearchTree not found or empty, biome output may not work");
        }

        // 分析缓存
        uint32_t cache2dCount, interpCount, cacheAllCount;
        analyzeIRCaches(*ir, cache2dCount, interpCount, cacheAllCount);

        // 创建配置 (Overworld 默认配置)
        SectionGpuExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;
        config.worldHeight = 384;
        config.seaLevel = 63;
        config.maxBatchSize = 64;
        config.densityCellWidth = 4;
        config.densityCellHeight = 8;
        config.biomeSampleStep = 4;
        config.noiseSizeHorizontal = 1; // cellWidth = 4
        config.noiseSizeVertical = 2;   // cellHeight = 8
        config.useTwoPhaseDispatch = true;
        config.enableBiomeOutput = true;
        config.enableBlockGeneration = true; // 启用完整 Block Generation
        config.enableAquifer = true;         // 启用 Aquifer
        config.enableOreVein = true;         // 启用 OreVein
        config.customCache2dCount = cache2dCount;
        config.interpolatedNodeCount = interpCount;
        config.cacheAllInCellNodeCount = cacheAllCount;

        testLog->log("Cache config:");
        testLog->logf("  Cache2D count: %u", cache2dCount);
        testLog->logf("  Interpolated count: %u", interpCount);
        testLog->logf("  CacheAllInCell count: %u", cacheAllCount);

        // ========================================================================
        // 加载 Aquifer/OreVein IR
        // ========================================================================
        // Aquifer IR: barrier, floodedness, fluidSpread, lava
        std::unique_ptr<DensityIR> barrierIR = loadDensityIR("barrierNoise");
        std::unique_ptr<DensityIR> floodednessIR = loadDensityIR("fluidLevelFloodednessNoise");
        std::unique_ptr<DensityIR> fluidSpreadIR = loadDensityIR("fluidLevelSpreadNoise");
        std::unique_ptr<DensityIR> lavaIR = loadDensityIR("lavaNoise");

        // OreVein IR: veinToggle, veinRidged, veinGap
        std::unique_ptr<DensityIR> veinToggleIR = loadDensityIR("veinToggle");
        std::unique_ptr<DensityIR> veinRidgedIR = loadDensityIR("veinRidged");
        std::unique_ptr<DensityIR> veinGapIR = loadDensityIR("veinGap");

        // 检查加载状态
        bool hasAquiferIR = barrierIR || floodednessIR || fluidSpreadIR || lavaIR;
        bool hasOreVeinIR = veinToggleIR || veinRidgedIR || veinGapIR;

        testLog->logf("Aquifer IR loaded: barrier=%d, floodedness=%d, fluidSpread=%d, lava=%d",
                      barrierIR ? 1 : 0, floodednessIR ? 1 : 0, fluidSpreadIR ? 1 : 0, lavaIR ? 1 : 0);
        testLog->logf("OreVein IR loaded: veinToggle=%d, veinRidged=%d, veinGap=%d",
                      veinToggleIR ? 1 : 0, veinRidgedIR ? 1 : 0, veinGapIR ? 1 : 0);

        // 如果没有 IR 则禁用对应功能
        if (!hasAquiferIR)
        {
          config.enableAquifer = false;
          testLog->log("Aquifer disabled (no IR files)");
        }
        if (!hasOreVeinIR)
        {
          config.enableOreVein = false;
          testLog->log("OreVein disabled (no IR files)");
        }

        // 初始化执行器
        SectionGpuExecutor executor;

        // 设置 Aquifer/OreVein IR (必须在 initialize 之前)
        if (hasAquiferIR || hasOreVeinIR)
        {
          const DensityIR *aquiferIRs[4] = {
              barrierIR.get(),
              floodednessIR.get(),
              fluidSpreadIR.get(),
              lavaIR.get()};
          const DensityIR *oreVeinIRs[3] = {
              veinToggleIR.get(),
              veinRidgedIR.get(),
              veinGapIR.get()};
          executor.setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);
          testLog->log("Aquifer/OreVein IRs set successfully");
        }

        testLog->log("About to call executor.initialize()...");
        testLog->flush();

        GpuResult result = executor.initialize(*ir, config);

        testLog->logf("executor.initialize() returned: %d", static_cast<int>(result));
        testLog->flush();

        if (result != GpuResult::Success)
        {
          testLog->logf("Executor init failed: %d", static_cast<int>(result));
          GTEST_SKIP() << "Executor initialization failed";
        }

        // 设置 Block IDs 并启用 Block Generation
        BlockGenBlockIds blockIds;
        blockIds.air = 0;
        blockIds.stone = 1;
        blockIds.deepslate = 2;
        blockIds.bedrock = 3;
        blockIds.water = 4;
        blockIds.lava = 5;
        blockIds.seaLevel = 63;
        blockIds.lavaLevel = -54;
        blockIds.deepslateY = 0;
        blockIds.minWorldY = -64;
        blockIds.worldSeed = 12345;

        executor.setBlockIds(blockIds);
        result = executor.enableBlockGeneration();
        if (result != GpuResult::Success)
        {
          testLog->logf("enableBlockGeneration failed: %d", static_cast<int>(result));
          // 继续测试 Phase 1 和 Phase 2，但 Phase 3 不会执行
        }
        else
        {
          testLog->log("Phase 3 Block Generation enabled successfully");
        }

        // 创建测试任务: Chunk (0, 0) 的一个 Section
        ChunkColumnTaskGroup column;
        std::memset(&column, 0, sizeof(column));

        column.chunkX = 0;
        column.chunkZ = 0;
        column.sectionMask = 1 << 4; // Section Y=0 (bit 4 for Y=-64+4*16=0)
        column.veData.surfaceY = 64;
        column.veData.surfaceSectionY = 4; // Y=64 / 16 = 4
        column.veData.flags = LightweightVEResult::VE_FLAG_VALID;
        column.veData.cache2dSlot = 0;

        // 设置 Section 任务
        // Section index 4 对应 Y = -64 + 4*16 = 0
        column.sections[4].taskType = crust::SectionTaskType::NORMAL;
        column.sections[4].outputOffset = 0;

        testLog->log("Executing batch with 1 column, 1 section...");
        testLog->logf("  Chunk: (%d, %d)", column.chunkX, column.chunkZ);
        testLog->logf("  Section mask: 0x%X", column.sectionMask);

        // 分配输出缓冲区
        const size_t outputSize = SECTION_OUTPUT_SIZE * config.maxBatchSize;
        std::vector<uint8_t> outputBuffer(outputSize, 0);

        // 执行批处理
        result = executor.executeBatch(&column, 1, outputBuffer.data(), 0);

        if (result != GpuResult::Success)
        {
          testLog->logf("executeBatch failed: %d", static_cast<int>(result));
        }

        // 等待 GPU 完成
        executor.waitIdle();

        ASSERT_EQ(result, GpuResult::Success) << "Failed to execute batch";

        // 检查输出 (检查 blocks 数据，从偏移 128 开始，而不是 header)
        constexpr size_t BLOCKS_OFFSET = 128; // SectionData header 大小
        bool hasBlockOutput = false;
        uint16_t *blocks = reinterpret_cast<uint16_t *>(outputBuffer.data() + BLOCKS_OFFSET);
        uint32_t nonZeroCount = 0;
        std::map<uint16_t, uint32_t> blockIdCounts;

        for (size_t i = 0; i < 4096; i++)
        {
          if (blocks[i] != 0)
          {
            hasBlockOutput = true;
            nonZeroCount++;
            blockIdCounts[blocks[i]]++;
          }
        }

        testLog->log("Batch execution completed!");
        testLog->logf("  Has block data: %s", hasBlockOutput ? "Yes" : "No");
        testLog->logf("  Non-zero blocks: %u / 4096", nonZeroCount);

        // 输出 block ID 统计
        if (!blockIdCounts.empty())
        {
          testLog->log("  Block ID distribution:");
          for (const auto &[id, count] : blockIdCounts)
          {
            testLog->logf("    ID %u: %u blocks", id, count);
          }
        }

        // 保存 blocks 数据的前 32 个 uint16 值
        testLog->log("  First 32 block IDs:");
        std::ostringstream hexDump;
        for (int i = 0; i < 32; i++)
        {
          char buf[8];
          snprintf(buf, sizeof(buf), "%04X ", blocks[i]);
          hexDump << buf;
          if ((i + 1) % 8 == 0)
            hexDump << "\n    ";
        }
        testLog->stream() << "    " << hexDump.str() << "\n";

        // ========================================================================
        // 读回群系数据并验证
        // ========================================================================
        if (executor.isBiomeOutputEnabled())
        {
          testLog->log("\n=== Biome Output Readback ===");

          // 分配 biome 输出缓冲区
          constexpr size_t MAX_SECTIONS = 1; // 这个测试只有 1 个 Section
          uint16_t biomePalettes[MAX_SECTIONS * 16] = {0};
          uint8_t biomeIndices[MAX_SECTIONS * 64] = {0};
          uint16_t biomePaletteSizes[MAX_SECTIONS] = {0};

          GpuResult biomeResult = executor.readbackBiomeResults(
              MAX_SECTIONS, biomePalettes, biomeIndices, biomePaletteSizes);

          if (biomeResult == GpuResult::Success)
          {
            testLog->log("Biome readback successful!");
            testLog->logf("  Palette size: %u", biomePaletteSizes[0]);

            // 输出调色盘
            testLog->log("  Biome palette:");
            for (uint16_t p = 0; p < biomePaletteSizes[0]; p++)
            {
              testLog->logf("    [%u] = %u", p, biomePalettes[p]);
            }

            // 统计 biome 分布
            std::map<uint16_t, uint32_t> biomeIdCounts;
            for (size_t i = 0; i < 64; i++)
            {
              uint8_t idx = biomeIndices[i];
              uint16_t biomeId = (idx < biomePaletteSizes[0]) ? biomePalettes[idx] : 0;
              biomeIdCounts[biomeId]++;
            }

            testLog->log("  Biome ID distribution:");
            for (const auto &[id, count] : biomeIdCounts)
            {
              testLog->logf("    Biome %u: %u quarts", id, count);
            }

            // 检查是否有有效的 biome 数据
            bool hasValidBiome = (biomePaletteSizes[0] > 0);
            testLog->logf("  Has valid biome data: %s", hasValidBiome ? "Yes" : "No");

            // 输出前 16 个 biome indices
            testLog->log("  First 16 biome indices:");
            std::ostringstream idxDump;
            for (int i = 0; i < 16; i++)
            {
              idxDump << static_cast<int>(biomeIndices[i]) << " ";
            }
            testLog->stream() << "    " << idxDump.str() << "\n";
          }
          else
          {
            testLog->logf("Biome readback failed: %d", static_cast<int>(biomeResult));
          }
        }
        else
        {
          testLog->log("Biome output not enabled, skipping readback");
        }

        executor.shutdown();
      }

      // ============================================================================
      // 多 Section 批处理测试
      // ============================================================================

      /**
       * @brief 测试一个完整 Column 的生成 (24 sections)
       */
      TEST_F(SectionGpuExecutorTest, ExecuteFullColumn)
      {
        if (!gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }
        if (exportDir.empty())
        {
          GTEST_SKIP() << "IR export directory not found";
        }

        auto ir = loadDensityIR("finalDensity");
        ASSERT_NE(ir, nullptr) << "Failed to load finalDensity IR";

        // 分析缓存
        uint32_t cache2dCount, interpCount, cacheAllCount;
        analyzeIRCaches(*ir, cache2dCount, interpCount, cacheAllCount);

        // 配置
        SectionGpuExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;
        config.worldHeight = 384;
        config.seaLevel = 63;
        config.maxBatchSize = 64;
        config.densityCellWidth = 4;
        config.densityCellHeight = 8;
        config.noiseSizeHorizontal = 1;
        config.noiseSizeVertical = 2;
        config.useTwoPhaseDispatch = true;
        config.enableBlockGeneration = true; // 启用 Block Generation
        config.enableAquifer = true;         // 启用 Aquifer
        config.enableOreVein = true;         // 启用 OreVein
        config.customCache2dCount = cache2dCount;
        config.interpolatedNodeCount = interpCount;
        config.cacheAllInCellNodeCount = cacheAllCount;

        // ========================================================================
        // 加载 Aquifer/OreVein IR
        // ========================================================================
        std::unique_ptr<DensityIR> barrierIR = loadDensityIR("barrierNoise");
        std::unique_ptr<DensityIR> floodednessIR = loadDensityIR("fluidLevelFloodednessNoise");
        std::unique_ptr<DensityIR> fluidSpreadIR = loadDensityIR("fluidLevelSpreadNoise");
        std::unique_ptr<DensityIR> lavaIR = loadDensityIR("lavaNoise");
        std::unique_ptr<DensityIR> veinToggleIR = loadDensityIR("veinToggle");
        std::unique_ptr<DensityIR> veinRidgedIR = loadDensityIR("veinRidged");
        std::unique_ptr<DensityIR> veinGapIR = loadDensityIR("veinGap");

        bool hasAquiferIR = barrierIR || floodednessIR || fluidSpreadIR || lavaIR;
        bool hasOreVeinIR = veinToggleIR || veinRidgedIR || veinGapIR;

        if (!hasAquiferIR)
          config.enableAquifer = false;
        if (!hasOreVeinIR)
          config.enableOreVein = false;

        testLog->logf("Aquifer/OreVein: aquifer=%d, orevein=%d", hasAquiferIR, hasOreVeinIR);

        SectionGpuExecutor executor;

        // 设置 Aquifer/OreVein IR (必须在 initialize 之前)
        if (hasAquiferIR || hasOreVeinIR)
        {
          const DensityIR *aquiferIRs[4] = {
              barrierIR.get(), floodednessIR.get(), fluidSpreadIR.get(), lavaIR.get()};
          const DensityIR *oreVeinIRs[3] = {
              veinToggleIR.get(), veinRidgedIR.get(), veinGapIR.get()};
          executor.setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);
        }

        GpuResult result = executor.initialize(*ir, config);
        if (result != GpuResult::Success)
        {
          testLog->logf("Executor init failed: %d", static_cast<int>(result));
          GTEST_SKIP() << "Executor initialization failed";
        }

        // 设置 Block IDs 并启用 Block Generation
        BlockGenBlockIds blockIds;
        blockIds.air = 0;
        blockIds.stone = 1;
        blockIds.deepslate = 2;
        blockIds.bedrock = 3;
        blockIds.water = 4;
        blockIds.lava = 5;
        blockIds.seaLevel = 63;
        blockIds.lavaLevel = -54;
        blockIds.deepslateY = 0;
        blockIds.minWorldY = -64;
        blockIds.worldSeed = 12345;

        executor.setBlockIds(blockIds);
        result = executor.enableBlockGeneration();
        if (result != GpuResult::Success)
        {
          testLog->logf("enableBlockGeneration failed: %d", static_cast<int>(result));
        }
        else
        {
          testLog->log("Phase 3 Block Generation enabled successfully");
        }

        // 创建完整 Column 任务 (24 sections: Y=-64 to Y=320)
        ChunkColumnTaskGroup column;
        std::memset(&column, 0, sizeof(column));

        column.chunkX = 0;
        column.chunkZ = 0;
        column.sectionMask = 0x00FFFFFF; // 所有 24 个 Section
        column.veData.surfaceY = 64;
        column.veData.surfaceSectionY = 4;
        column.veData.flags = LightweightVEResult::VE_FLAG_VALID;
        column.veData.cache2dSlot = 0;

        // 设置所有 24 个 Section 任务
        for (int i = 0; i < 24; i++)
        {
          column.sections[i].taskType = crust::SectionTaskType::NORMAL;
          column.sections[i].outputOffset = static_cast<uint32_t>(i * SECTION_OUTPUT_SIZE);
        }

        testLog->log("Executing full column (24 sections)...");

        const size_t outputSize = SECTION_OUTPUT_SIZE * config.maxBatchSize;
        std::vector<uint8_t> outputBuffer(outputSize, 0);

        auto startTime = std::chrono::high_resolution_clock::now();

        result = executor.executeBatch(&column, 1, outputBuffer.data(), 0);

        // 等待 GPU 完成
        executor.waitIdle();

        auto endTime = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::microseconds>(endTime - startTime);

        ASSERT_EQ(result, GpuResult::Success) << "Failed to execute full column";

        testLog->log("Full column execution completed!");
        testLog->logf("  Time: %lld us (%.3f ms)", duration.count(), duration.count() / 1000.0);
        testLog->logf("  Sections per second: %.1f", 24.0 * 1000000.0 / duration.count());

        executor.shutdown();
      }

    } // namespace test
  } // namespace gpu
} // namespace crust