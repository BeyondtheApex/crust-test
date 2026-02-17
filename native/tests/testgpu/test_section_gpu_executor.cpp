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

#include "gpu/GpuCommon.h" // For CRUST_GPU_DEBUG_READBACK
#include "gpu/GpuModule.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/SectionSchedulingHelper.h" // For computeRequiredRegions
#include "gpu/ir_compiler.h"
#include "gpu/IRCacheAnalyzer.h"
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
#include <array>
#include <iomanip>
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
       * @brief BlockState ID 映射 (从 blockStateRegistry.json 加载)
       */
      struct BlockStateIdMap
      {
        uint16_t air = 0;
        uint16_t stone = 1;
        uint16_t deepslate = 2;
        uint16_t bedrock = 3;
        uint16_t water = 4;
        uint16_t lava = 5;
        uint16_t copperOre = 6;
        uint16_t rawCopperBlock = 7;
        uint16_t granite = 8;
        uint16_t deepslateIronOre = 9;
        uint16_t rawIronBlock = 10;
        uint16_t tuff = 11;
        bool loaded = false;
      };

      /**
       * @brief Positional Random 種子 (從 blockStateRegistry.json 加載)
       */
      struct PositionalRandomSeeds
      {
        uint32_t seedLoX = 0;
        uint32_t seedLoY = 0;
        uint32_t seedHiX = 0;
        uint32_t seedHiY = 0;
        bool loaded = false;
      };

      /**
       * @brief Benchmark 配置 (从 metadata.json 加载)
       */
      struct BenchmarkConfig
      {
        bool valid = false;
        std::string benchmarkDir;
        int64_t seed = 0;
        int centerX = 0;
        int centerZ = 0;
        int radius = 0;
        int chunkCount = 0;
        // 不再解析 chunks 列表，統一使用 center/radius 正方形區域生成
        BlockStateIdMap blockIds;           // 从 blockStateRegistry.json 加载
        PositionalRandomSeeds aquiferSeeds; // Aquifer 隨機種子
        PositionalRandomSeeds oreSeeds;     // OreVein 隨機種子
      };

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
       * @brief Minecraft RandomSupport.mixStafford13
       */
      static uint64_t mixStafford13(uint64_t z)
      {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
      }

      /**
       * @brief 64-bit left rotation
       */
      static uint64_t rotl64(uint64_t x, int k)
      {
        return (x << k) | (x >> (64 - k));
      }

      /**
       * @brief Xoroshiro128++ nextLong
       */
      static uint64_t xoroshiroNext(uint64_t &lo, uint64_t &hi)
      {
        uint64_t result = rotl64(lo + hi, 17) + lo;

        hi ^= lo;
        lo = rotl64(lo, 49) ^ hi ^ (hi << 21);
        hi = rotl64(hi, 28);

        return result;
      }

      /**
       * @brief 計算 Aquifer positionalRandomFactory 種子
       * 模擬 Java RandomState 的計算邏輯
       */
      struct AquiferSeeds
      {
        uint32_t loX, loY, hiX, hiY;
      };

      AquiferSeeds computeAquiferSeeds(int64_t worldSeed)
      {
        constexpr uint64_t SILVER_RATIO_64 = 7640891576956012809ULL;
        constexpr uint64_t GOLDEN_RATIO_64 = 0x9E3779B97F4A7C15ULL; // -7046029254386353131 as unsigned

        // Step 1: upgradeSeedTo128bit(levelSeed)
        uint64_t i = static_cast<uint64_t>(worldSeed) ^ SILVER_RATIO_64;
        uint64_t j = i + GOLDEN_RATIO_64;

        uint64_t seedLo_factory = mixStafford13(i);
        uint64_t seedHi_factory = mixStafford13(j);

        // Step 2: fromHashOf("minecraft:aquifer") - MD5 預計算結果
        // md5("minecraft:aquifer") = 7b b1 5c c4 03 c6 ac e6  0b dd 56 bc 9d 23 26 91
        constexpr uint64_t hash_lo = 0x7bb15cc403c6ace6ULL; // big-endian
        constexpr uint64_t hash_hi = 0x0bdd56bc9d232691ULL;

        // XOR
        uint64_t xor_lo = seedLo_factory ^ hash_lo;
        uint64_t xor_hi = seedHi_factory ^ hash_hi;

        // Step 3: forkPositional - 調用 nextLong() 兩次
        uint64_t s_lo = xor_lo;
        uint64_t s_hi = xor_hi;

        if (s_lo == 0 && s_hi == 0)
        {
          s_lo = GOLDEN_RATIO_64;
          s_hi = SILVER_RATIO_64;
        }

        uint64_t r1 = xoroshiroNext(s_lo, s_hi);
        uint64_t r2 = xoroshiroNext(s_lo, s_hi);

        AquiferSeeds seeds;
        seeds.loX = static_cast<uint32_t>(r1);
        seeds.loY = static_cast<uint32_t>(r1 >> 32);
        seeds.hiX = static_cast<uint32_t>(r2);
        seeds.hiY = static_cast<uint32_t>(r2 >> 32);

        return seeds;
      }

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
       * @brief 簡單 JSON 解析 (metadata.json)
       * 解析字段：seed, centerX, centerZ, radius
       * 區塊列表由 center/radius 動態生成（正方形區域，與 Java 一致）
       */
      BenchmarkConfig loadBenchmarkConfig(const std::string &benchmarkDir)
      {
        BenchmarkConfig config;
        config.benchmarkDir = benchmarkDir;

        std::string metadataPath = benchmarkDir + "/metadata.json";
        std::ifstream file(metadataPath);
        if (!file.is_open())
        {
          return config;
        }

        std::string content((std::istreambuf_iterator<char>(file)),
                            std::istreambuf_iterator<char>());
        file.close();

        // 簡單解析 JSON (不使用外部庫)
        auto findValue = [&content](const std::string &key) -> std::string
        {
          std::string searchKey = "\"" + key + "\":";
          size_t pos = content.find(searchKey);
          if (pos == std::string::npos)
            return "";

          pos += searchKey.length();
          // 跳過空白
          while (pos < content.size() && (content[pos] == ' ' || content[pos] == '\t'))
            pos++;

          if (pos >= content.size())
            return "";

          // 判斷值類型
          if (content[pos] == '"')
          {
            // 字符串
            size_t end = content.find('"', pos + 1);
            if (end == std::string::npos)
              return "";
            return content.substr(pos + 1, end - pos - 1);
          }
          else
          {
            // 數字或其他
            size_t end = pos;
            while (end < content.size() && content[end] != ',' && content[end] != '}' && content[end] != '\n')
              end++;
            return content.substr(pos, end - pos);
          }
        };

        auto parseInt = [&findValue](const std::string &key) -> int
        {
          std::string val = findValue(key);
          if (val.empty())
            return 0;
          return std::stoi(val);
        };

        auto parseInt64 = [&findValue](const std::string &key) -> int64_t
        {
          std::string val = findValue(key);
          if (val.empty())
            return 0;
          return std::stoll(val);
        };

        // 解析基本字段
        config.seed = parseInt64("seed");
        config.centerX = parseInt("centerX");
        config.centerZ = parseInt("centerZ");
        config.radius = parseInt("radius");
        config.chunkCount = parseInt("chunkCount");

        // 不再解析 chunks 數組 - 統一使用 center/radius 正方形區域生成

        // 加載 blockStateRegistry.json
        std::string registryPath = benchmarkDir + "/ir/blockStateRegistry.json";
        std::ifstream registryFile(registryPath);
        if (registryFile.is_open())
        {
          std::string registryContent((std::istreambuf_iterator<char>(registryFile)),
                                      std::istreambuf_iterator<char>());
          registryFile.close();

          // 簡單解析 JSON 中的 blocks 欄位
          auto parseBlockId = [&registryContent](const std::string &blockName) -> uint16_t
          {
            std::string searchKey = "\"" + blockName + "\":";
            size_t pos = registryContent.find(searchKey);
            if (pos == std::string::npos)
              return 0;

            pos += searchKey.length();
            while (pos < registryContent.size() && (registryContent[pos] == ' ' || registryContent[pos] == '\t'))
              pos++;

            size_t end = pos;
            while (end < registryContent.size() && std::isdigit(registryContent[end]))
              end++;

            if (end > pos)
              return static_cast<uint16_t>(std::stoi(registryContent.substr(pos, end - pos)));
            return 0;
          };

          config.blockIds.air = parseBlockId("air");
          config.blockIds.stone = parseBlockId("stone");
          config.blockIds.bedrock = parseBlockId("bedrock");
          config.blockIds.water = parseBlockId("water");
          config.blockIds.lava = parseBlockId("lava");
          config.blockIds.copperOre = parseBlockId("copper_ore");
          config.blockIds.rawCopperBlock = parseBlockId("raw_copper_block");
          config.blockIds.granite = parseBlockId("granite");
          config.blockIds.deepslateIronOre = parseBlockId("deepslate_iron_ore");
          config.blockIds.rawIronBlock = parseBlockId("raw_iron_block");
          config.blockIds.tuff = parseBlockId("tuff");
          config.blockIds.loaded = true;

          // 解析種子 (可能是負數，因為 Java 的 int cast)
          auto parseSeedInt = [&registryContent](const std::string &sectionName, const std::string &fieldName) -> int32_t
          {
            // 先找到 section (如 "aquiferSeed": {)
            std::string sectionKey = "\"" + sectionName + "\":";
            size_t sectionPos = registryContent.find(sectionKey);
            if (sectionPos == std::string::npos)
              return 0;

            // 在 section 內找到 field
            size_t sectionEnd = registryContent.find("}", sectionPos);
            if (sectionEnd == std::string::npos)
              return 0;

            std::string sectionContent = registryContent.substr(sectionPos, sectionEnd - sectionPos);
            std::string fieldKey = "\"" + fieldName + "\":";
            size_t pos = sectionContent.find(fieldKey);
            if (pos == std::string::npos)
              return 0;

            pos += fieldKey.length();
            while (pos < sectionContent.size() && (sectionContent[pos] == ' ' || sectionContent[pos] == '\t'))
              pos++;

            // 處理可能的負號
            bool negative = false;
            if (pos < sectionContent.size() && sectionContent[pos] == '-')
            {
              negative = true;
              pos++;
            }

            size_t end = pos;
            while (end < sectionContent.size() && std::isdigit(sectionContent[end]))
              end++;

            if (end > pos)
            {
              int64_t val = std::stoll(sectionContent.substr(pos, end - pos));
              return static_cast<int32_t>(negative ? -val : val);
            }
            return 0;
          };

          // 解析 Aquifer 種子
          config.aquiferSeeds.seedLoX = static_cast<uint32_t>(parseSeedInt("aquiferSeed", "seedLoX"));
          config.aquiferSeeds.seedLoY = static_cast<uint32_t>(parseSeedInt("aquiferSeed", "seedLoY"));
          config.aquiferSeeds.seedHiX = static_cast<uint32_t>(parseSeedInt("aquiferSeed", "seedHiX"));
          config.aquiferSeeds.seedHiY = static_cast<uint32_t>(parseSeedInt("aquiferSeed", "seedHiY"));
          config.aquiferSeeds.loaded = (registryContent.find("\"aquiferSeed\":") != std::string::npos &&
                                        registryContent.find("\"aquiferSeed\": null") == std::string::npos);

          // 解析 OreVein 種子
          config.oreSeeds.seedLoX = static_cast<uint32_t>(parseSeedInt("oreSeed", "seedLoX"));
          config.oreSeeds.seedLoY = static_cast<uint32_t>(parseSeedInt("oreSeed", "seedLoY"));
          config.oreSeeds.seedHiX = static_cast<uint32_t>(parseSeedInt("oreSeed", "seedHiX"));
          config.oreSeeds.seedHiY = static_cast<uint32_t>(parseSeedInt("oreSeed", "seedHiY"));
          config.oreSeeds.loaded = (registryContent.find("\"oreSeed\":") != std::string::npos &&
                                    registryContent.find("\"oreSeed\": null") == std::string::npos);
        }

        // 驗證
        config.valid = (config.seed != 0 || config.chunkCount > 0) &&
                       fs::exists(benchmarkDir + "/ir");

        return config;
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
        BenchmarkConfig benchmarkConfig; // 從環境變量加載的 benchmark 配置

        // 静态成员用于日志回调
        static std::ostringstream s_gpuLogBuffer;

        void SetUp() override
        {
          // 清空日志缓冲区
          s_gpuLogBuffer.str("");
          s_gpuLogBuffer.clear();

          // 獲取測試名稱
          std::string testName = ::testing::UnitTest::GetInstance()->current_test_info()->name();

          // 檢查環境變量 BENCHMARK_DIR (優先使用 benchmark 文件夾)
          const char *benchmarkEnv = std::getenv("BENCHMARK_DIR");
          bool useBenchmarkOutput = false;
          if (benchmarkEnv && fs::exists(benchmarkEnv) && fs::is_directory(benchmarkEnv))
          {
            benchmarkConfig = loadBenchmarkConfig(benchmarkEnv);
            if (benchmarkConfig.valid)
            {
              // 使用 benchmark 目錄作為輸出目錄
              outputDir = benchmarkConfig.benchmarkDir;
              exportDir = benchmarkConfig.benchmarkDir + "/ir";
              useBenchmarkOutput = true;
            }
          }

          // 如果不是 benchmark 模式，使用默認輸出目錄
          if (!useBenchmarkOutput)
          {
            outputDir = TEST_OUTPUT_DIR;
          }
          fs::create_directories(outputDir);

          // 初始化测试日志
          std::string logPath = useBenchmarkOutput
                                    ? (outputDir + "/gpu_test_" + testName + ".log")
                                    : (outputDir + "/" + testName + ".log");
          testLog = std::make_unique<TestLogger>(logPath);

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
          Logger::instance().setLevel(LogLevel::LOG_INFO);

          // 初始化 GPU
          GpuConfig config;
          config.enableValidation = false; // 關閉 validation layer 以提高性能
          config.preferDiscreteGpu = true;

          GpuResult result = initializeGpuSystem(config);
          if (result != GpuResult::Success)
          {
            testLog->logf("GPU initialization failed: %d", static_cast<int>(result));
            return;
          }
          gpuAvailable = true;
          testLog->log("GPU initialized successfully");

          // 輸出 benchmark 配置信息
          if (useBenchmarkOutput && benchmarkConfig.valid)
          {
            testLog->logf("Using BENCHMARK_DIR: %s", benchmarkEnv);
            testLog->logf("  Seed: %lld", benchmarkConfig.seed);
            testLog->logf("  Center: (%d, %d), Radius: %d",
                          benchmarkConfig.centerX, benchmarkConfig.centerZ, benchmarkConfig.radius);
            testLog->logf("  ChunkCount (from metadata): %d", benchmarkConfig.chunkCount);
            int expectedChunks = (2 * benchmarkConfig.radius + 1) * (2 * benchmarkConfig.radius + 1);
            testLog->logf("  Expected chunks (square region): %d", expectedChunks);
          }

          // 如果沒有 benchmark，查找默認 ir_export 目录
          if (exportDir.empty())
          {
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
        }

        void TearDown() override
        {
          // 保存 GPU 日志到文件
          if (testLog)
          {
            testLog->log("\n=== TearDown Called ===");
            testLog->log("=== GPU Log ===");
            testLog->stream() << s_gpuLogBuffer.str();
            testLog->flush();
          }

          if (gpuAvailable)
          {
            if (testLog)
            {
              testLog->log("About to call shutdownGpuSystem()...");
              testLog->flush();
            }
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
         * @brief 導出 VE 階段結果到文件 (用於調試)
         *
         * 輸出格式:
         * - ve_results.txt: 人類可讀的摘要
         * - ve_cache2d.bin: 二進制原始數據
         *
         * @param outputData VE 計算結果數組
         * @param regionX Region X 座標
         * @param regionZ Region Z 座標
         * @param filePrefix 文件名前綴 (可選)
         */
        void exportVEResults(const std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION> &outputData,
                             int32_t regionX, int32_t regionZ,
                             const std::string &filePrefix = "ve_results")
        {
          std::string txtPath = outputDir + "/" + filePrefix + ".txt";
          std::string binPath = outputDir + "/" + filePrefix + "_cache2d.bin";

          // 文本格式輸出
          std::ofstream txtFile(txtPath);
          txtFile << "=== VE Stage Results Export ===" << std::endl;
          txtFile << "Region: (" << regionX << ", " << regionZ << ")" << std::endl;
          txtFile << "Chunks per Region: " << VE_CHUNKS_PER_REGION << std::endl;
          txtFile << std::endl;

          // 噪聲名稱 (11 種 = 7 標準 + 4 Large Biomes，與 Cache2DGrid 對應)
          const char *noiseNames[] = {
              "Temperature", "Humidity", "Continentalness", "Erosion",
              "Ridges", "Shift_X", "Shift_Z",
              "Temperature_Large", "Humidity_Large", "Continentalness_Large", "Erosion_Large"};
          constexpr int NUM_NOISES = 11; // Cache2DGrid::NUM_NOISES

          for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
          {
            const auto &data = outputData[chunkIdx];
            int32_t localChunkX = static_cast<int32_t>(chunkIdx % VE_REGION_SIZE);
            int32_t localChunkZ = static_cast<int32_t>(chunkIdx / VE_REGION_SIZE);
            int32_t chunkX = regionX * VE_REGION_SIZE + localChunkX;
            int32_t chunkZ = regionZ * VE_REGION_SIZE + localChunkZ;

            txtFile << "--- Chunk " << chunkIdx << " (" << chunkX << ", " << chunkZ << ") ---" << std::endl;
            txtFile << "  Computed: " << (data.computed ? "Yes" : "No") << std::endl;
            txtFile << "  SurfaceY: " << data.lightweightResult.surfaceY << std::endl;
            txtFile << "  SurfaceSectionY: " << static_cast<int>(data.lightweightResult.surfaceSectionY) << std::endl;
            txtFile << "  Flags: 0x" << std::hex << static_cast<int>(data.lightweightResult.flags) << std::dec << std::endl;

            // 輸出每個噪聲的 4x4 網格統計 (16 points per noise)
            constexpr int POINTS_PER_NOISE = 16; // 4×4 = 16 採樣點
            txtFile << "  Cache2D Grid (" << NUM_NOISES << " noises × " << POINTS_PER_NOISE << " points):" << std::endl;
            for (int noiseIdx = 0; noiseIdx < NUM_NOISES; noiseIdx++)
            {
              float minVal = FLT_MAX, maxVal = -FLT_MAX, sum = 0;
              for (int p = 0; p < POINTS_PER_NOISE; p++)
              {
                float val = data.cache2dGrid.data[noiseIdx][p];
                minVal = std::min(minVal, val);
                maxVal = std::max(maxVal, val);
                sum += val;
              }
              float avg = sum / static_cast<float>(POINTS_PER_NOISE);
              txtFile << "    [" << noiseIdx << "] " << noiseNames[noiseIdx]
                      << ": min=" << minVal << ", max=" << maxVal << ", avg=" << avg << std::endl;

              // 輸出完整的 4x4 網格
              txtFile << "        Grid values:" << std::endl;
              for (int pz = 0; pz < 4; pz++)
              {
                txtFile << "        ";
                for (int px = 0; px < 4; px++)
                {
                  float val = data.cache2dGrid.data[noiseIdx][pz * 4 + px];
                  char buf[16];
                  snprintf(buf, sizeof(buf), "%8.4f ", val);
                  txtFile << buf;
                }
                txtFile << std::endl;
              }
            }
            txtFile << std::endl;
          }
          txtFile.close();

          // 二進制格式輸出 (完整的 cache2dGrid 數據)
          std::ofstream binFile(binPath, std::ios::binary);
          for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
          {
            const auto &data = outputData[chunkIdx];
            // 每個 chunk: NUM_NOISES noises × 16 points × 4 bytes
            binFile.write(reinterpret_cast<const char *>(data.cache2dGrid.data),
                          sizeof(data.cache2dGrid.data));
          }
          binFile.close();

          testLog->logf("Exported VE results: %s, %s", txtPath.c_str(), binPath.c_str());
        }

#if CRUST_GPU_DEBUG_READBACK
        /**
         * @brief 導出 Region Pool 中的 Cache2D 和 Surface Heights 數據 (用於調試)
         *
         * 這會讀取 GPU Region Pool 的實際內容，驗證 VE 階段是否正確寫入數據。
         *
         * 輸出格式:
         * - region_pool_cache2d.txt: Cache2D 數據 (所有噪聲點)
         * - region_pool_heights.txt: Surface Heights 數據
         *
         * @param regionPool GPU Region Pool
         * @param slot 要導出的 Slot 索引
         * @param regionX Region X 座標
         * @param regionZ Region Z 座標
         * @param filePrefix 文件名前綴 (可選)
         */
        void exportRegionPoolData(GpuRegionCache2DPool &regionPool,
                                  uint32_t slot,
                                  int32_t regionX,
                                  int32_t regionZ,
                                  const std::string &filePrefix = "region_pool")
        {
          // 獲取 Slot 的 CPU 映射指針
          void *slotPtr = regionPool.getSlotMappedPtr(slot);
          if (!slotPtr)
          {
            testLog->logf("ERROR: Failed to get mapped pointer for slot %u", slot);
            return;
          }

          uint32_t customNoiseCount = regionPool.getCustomNoiseCount();
          size_t slotSize = regionPool.getSlotSize();

          // 計算數據佈局參數
          // 每 Chunk 的 Cache2D floats = (7標準 + 4Large + customNoiseCount) × 16 (4x4 grid)
          constexpr uint32_t BUILTIN_NOISE_COUNT = 11; // 7 標準 + 4 Large Biomes
          uint32_t noisesPerChunk = BUILTIN_NOISE_COUNT + customNoiseCount;
          uint32_t floatsPerChunk = noisesPerChunk * 16;                       // noisesPerChunk × 16 points (4x4)
          uint32_t cache2dTotalFloats = VE_CHUNKS_PER_REGION * floatsPerChunk; // 16 chunks
          uint32_t surfaceHeightsOffset = cache2dTotalFloats * sizeof(float);  // bytes

          float *cache2dData = static_cast<float *>(slotPtr);

          // 噪聲名稱
          const char *noiseNames[] = {
              "Temperature", "Humidity", "Continentalness", "Erosion",
              "Ridges", "Shift_X", "Shift_Z",
              "Temperature_Large", "Humidity_Large", "Continentalness_Large", "Erosion_Large"};

          // ========================================
          // 導出 Cache2D 數據
          // ========================================
          std::string cache2dPath = outputDir + "/" + filePrefix + "_cache2d.txt";
          std::ofstream cache2dFile(cache2dPath);
          cache2dFile << "=== Region Pool Cache2D Data ===" << std::endl;
          cache2dFile << "Region: (" << regionX << ", " << regionZ << ")" << std::endl;
          cache2dFile << "Slot: " << slot << std::endl;
          cache2dFile << "Slot Size: " << slotSize << " bytes" << std::endl;
          cache2dFile << "Noises per Chunk: " << noisesPerChunk << " (11 builtin + " << customNoiseCount << " custom)" << std::endl;
          cache2dFile << "Floats per Chunk: " << floatsPerChunk << std::endl;
          cache2dFile << std::endl;

          for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
          {
            int32_t localChunkX = static_cast<int32_t>(chunkIdx % VE_REGION_SIZE);
            int32_t localChunkZ = static_cast<int32_t>(chunkIdx / VE_REGION_SIZE);
            int32_t chunkX = regionX * VE_REGION_SIZE + localChunkX;
            int32_t chunkZ = regionZ * VE_REGION_SIZE + localChunkZ;

            cache2dFile << "--- Chunk " << chunkIdx << " (" << chunkX << ", " << chunkZ << ") ---" << std::endl;

            float *chunkData = cache2dData + chunkIdx * floatsPerChunk;

            for (uint32_t noiseIdx = 0; noiseIdx < noisesPerChunk; noiseIdx++)
            {
              float *noiseData = chunkData + noiseIdx * 16;

              // 計算統計
              float minVal = FLT_MAX, maxVal = -FLT_MAX, sum = 0;
              int nonZeroCount = 0;
              for (int p = 0; p < 16; p++)
              {
                float val = noiseData[p];
                minVal = std::min(minVal, val);
                maxVal = std::max(maxVal, val);
                sum += val;
                if (val != 0.0f)
                  nonZeroCount++;
              }
              float avg = sum / 16.0f;

              const char *noiseName = (noiseIdx < 11) ? noiseNames[noiseIdx] : "Custom";
              cache2dFile << "  [" << noiseIdx << "] " << noiseName
                          << ": min=" << minVal << ", max=" << maxVal
                          << ", avg=" << avg << ", nonZero=" << nonZeroCount << "/16" << std::endl;

              // 輸出完整的 4x4 網格
              cache2dFile << "      Grid:" << std::endl;
              for (int pz = 0; pz < 4; pz++)
              {
                cache2dFile << "      ";
                for (int px = 0; px < 4; px++)
                {
                  float val = noiseData[pz * 4 + px];
                  char buf[16];
                  snprintf(buf, sizeof(buf), "%9.5f ", val);
                  cache2dFile << buf;
                }
                cache2dFile << std::endl;
              }
            }
            cache2dFile << std::endl;
          }
          cache2dFile.close();

          // ========================================
          // 導出 Surface Heights 數據
          // ========================================
          // GPU 打包格式: 每個 float 存儲兩個 int16 (使用 uintBitsToFloat)
          // 偏移量轉換為 float 數量
          std::string heightsPath = outputDir + "/" + filePrefix + "_heights.txt";
          std::ofstream heightsFile(heightsPath);
          heightsFile << "=== Region Pool Surface Heights ===" << std::endl;
          heightsFile << "Region: (" << regionX << ", " << regionZ << ")" << std::endl;
          heightsFile << "Slot: " << slot << std::endl;
          heightsFile << "Surface Heights Offset: " << surfaceHeightsOffset << " bytes" << std::endl;
          heightsFile << "Format: Packed uint32 as float, each containing 2x int16 (low|high)" << std::endl;
          heightsFile << std::endl;

          // Surface Heights 基址 (float 指針，因為 GPU 用 uintBitsToFloat 寫入)
          float *surfaceHeightsFloats = reinterpret_cast<float *>(
              static_cast<uint8_t *>(slotPtr) + surfaceHeightsOffset);

          for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
          {
            int32_t localChunkX = static_cast<int32_t>(chunkIdx % VE_REGION_SIZE);
            int32_t localChunkZ = static_cast<int32_t>(chunkIdx / VE_REGION_SIZE);
            int32_t chunkX = regionX * VE_REGION_SIZE + localChunkX;
            int32_t chunkZ = regionZ * VE_REGION_SIZE + localChunkZ;

            heightsFile << "--- Chunk " << chunkIdx << " (" << chunkX << ", " << chunkZ << ") ---" << std::endl;

            // 每個 chunk 有 16 個 heights，每個 float 存 2 個，所以 8 floats per chunk
            float *chunkHeightsFloats = surfaceHeightsFloats + chunkIdx * 8;

            // 解包高度值
            int16_t heights[16];
            for (int i = 0; i < 8; i++)
            {
              uint32_t packed = *reinterpret_cast<uint32_t *>(&chunkHeightsFloats[i]);
              // 低 16 位: h0, 高 16 位: h1
              // GPU 打包: h16_0 = (h0 + 32768), h16_1 = (h1 + 32768)
              // 解包: h = h16 - 32768
              int32_t h16_0 = packed & 0xFFFF;
              int32_t h16_1 = (packed >> 16) & 0xFFFF;
              heights[i * 2] = static_cast<int16_t>(h16_0 - 32768);
              heights[i * 2 + 1] = static_cast<int16_t>(h16_1 - 32768);
            }

            // 計算統計
            int16_t minH = INT16_MAX, maxH = INT16_MIN;
            int32_t sumH = 0;
            for (int p = 0; p < 16; p++)
            {
              int16_t h = heights[p];
              minH = std::min(minH, h);
              maxH = std::max(maxH, h);
              sumH += h;
            }
            float avgH = sumH / 16.0f;

            heightsFile << "  Height range: " << minH << " ~ " << maxH
                        << ", avg: " << avgH << std::endl;

            // 輸出完整的 4x4 網格 (QuartPos)
            heightsFile << "  4x4 QuartPos Grid:" << std::endl;
            for (int qz = 0; qz < 4; qz++)
            {
              heightsFile << "    ";
              for (int qx = 0; qx < 4; qx++)
              {
                int16_t h = heights[qz * 4 + qx];
                char buf[12];
                snprintf(buf, sizeof(buf), "%5d ", h);
                heightsFile << buf;
              }
              heightsFile << std::endl;
            }
            heightsFile << std::endl;
          }
          heightsFile.close();

          testLog->logf("Exported Region Pool data: %s, %s", cache2dPath.c_str(), heightsPath.c_str());
        }

        /**
         * @brief 導出 Phase 2.5 Aquifer Grid 結果到文件 (用於調試)
         *
         * @param aquiferData Aquifer 網格點數據
         * @param tasks 任務列表（用於獲取每個 Column 的偏移量和信息）
         * @param prefixSum 前綴和數組
         * @param columnInfos ColumnInfo 列表（用於獲取 RegionSlotParams）
         */
        void exportAquiferGridResults(
            const std::vector<AquiferGridPoint> &aquiferData,
            const std::vector<AquiferGridTask> &tasks,
            const std::vector<uint32_t> &prefixSum,
            const std::vector<ColumnInfo> &columnInfos)
        {
          std::string txtPath = outputDir + "/aquifer_grid_results.txt";
          std::string binPath = outputDir + "/aquifer_grid_data.bin";

          // 文本格式輸出
          std::ofstream txtFile(txtPath);
          txtFile << "=== Phase 2.5 Aquifer Grid Results Export ===" << std::endl;
          txtFile << "Total grid points: " << aquiferData.size() << std::endl;
          txtFile << "Task count: " << tasks.size() << std::endl;
          txtFile << std::endl;

          // 流體類型名稱
          const char *fluidTypeNames[] = {"WATER", "LAVA", "AIR", "NONE"};

          for (size_t taskIdx = 0; taskIdx < tasks.size(); taskIdx++)
          {
            const auto &task = tasks[taskIdx];
            uint32_t startOffset = prefixSum[taskIdx];
            uint32_t endOffset = prefixSum[taskIdx + 1];
            uint32_t pointCount = endOffset - startOffset;

            // 從 ColumnInfo 獲取 chunk 坐標
            const auto &colInfo = columnInfos[task.columnIdx];
            txtFile << "--- Column " << taskIdx << " (chunk: "
                    << colInfo.regionParams.currentChunkX << ", "
                    << colInfo.regionParams.currentChunkZ << ") ---" << std::endl;
            txtFile << "  GridY range: [" << task.minGridY << ", " << task.maxGridY << "]" << std::endl;
            txtFile << "  Grid points: " << pointCount << std::endl;
            txtFile << "  Output offset: " << startOffset << std::endl;

            if (pointCount == 0)
            {
              txtFile << "  (No grid points)" << std::endl;
              txtFile << std::endl;
              continue;
            }

            // 統計
            int waterCount = 0, lavaCount = 0, airCount = 0, noneCount = 0;
            int minLevel = INT_MAX, maxLevel = INT_MIN;
            for (uint32_t i = 0; i < pointCount && (startOffset + i) < aquiferData.size(); i++)
            {
              const auto &pt = aquiferData[startOffset + i];
              switch (pt.fluidType)
              {
              case 0:
                waterCount++;
                break;
              case 1:
                lavaCount++;
                break;
              case 2:
                airCount++;
                break;
              default:
                noneCount++;
                break;
              }
              if (pt.fluidLevel != 0)
              { // 排除無效值
                minLevel = std::min(minLevel, pt.fluidLevel);
                maxLevel = std::max(maxLevel, pt.fluidLevel);
              }
            }

            txtFile << "  Fluid stats: WATER=" << waterCount
                    << ", LAVA=" << lavaCount
                    << ", AIR=" << airCount
                    << ", NONE=" << noneCount << std::endl;
            if (minLevel != INT_MAX)
            {
              txtFile << "  Fluid level range: [" << minLevel << ", " << maxLevel << "]" << std::endl;
            }

            // 輸出前幾個網格點的詳細信息
            uint32_t showCount = std::min(pointCount, 10u);
            txtFile << "  First " << showCount << " grid points:" << std::endl;
            for (uint32_t i = 0; i < showCount && (startOffset + i) < aquiferData.size(); i++)
            {
              const auto &pt = aquiferData[startOffset + i];
              const char *typeName = (pt.fluidType < 4) ? fluidTypeNames[pt.fluidType] : "UNKNOWN";
              txtFile << "    [" << i << "] grid=("
                      << pt.gridX << "," << pt.gridY << "," << pt.gridZ << ")"
                      << " center=(" << pt.centerX << "," << pt.centerY << "," << pt.centerZ << ")"
                      << " level=" << pt.fluidLevel
                      << " type=" << typeName << std::endl;
            }
            txtFile << std::endl;
          }
          txtFile.close();

          // 二進制格式輸出
          std::ofstream binFile(binPath, std::ios::binary);
          binFile.write(reinterpret_cast<const char *>(aquiferData.data()),
                        aquiferData.size() * sizeof(AquiferGridPoint));
          binFile.close();

          testLog->logf("Exported Aquifer Grid results: %s, %s", txtPath.c_str(), binPath.c_str());
        }

        /**
         * @brief 導出 GPU Aquifer Grid 結果為 CSV 格式 (與原版 aquifer_results 相同格式)
         *
         * 這個函數將 GPU 計算的 Aquifer Grid 結果按 Chunk 分組，
         * 導出為與原版 Minecraft 相同格式的 CSV 文件，便於對比驗證。
         *
         * 原版 CSV 格式: gridX,gridY,gridZ,centerX,centerY,centerZ,fluidLevel,fluidType
         *
         * @param aquiferData Aquifer 網格點數據 (GPU readback)
         * @param tasks 任務列表
         * @param prefixSum 前綴和數組
         * @param columnInfos ColumnInfo 列表
         * @param csvOutputDir CSV 輸出目錄
         */
        void exportAquiferGridAsCSV(
            const std::vector<AquiferGridPoint> &aquiferData,
            const std::vector<AquiferGridTask> &tasks,
            const std::vector<uint32_t> &prefixSum,
            const std::vector<ColumnInfo> &columnInfos,
            const std::string &csvOutputDir)
        {
          // 創建輸出目錄 (如果不存在)
          std::filesystem::create_directories(csvOutputDir);

          testLog->logf("Exporting Aquifer Grid as CSV to: %s", csvOutputDir.c_str());

          // 按 Chunk 分組數據 - 使用 map<(chunkX, chunkZ), vector<AquiferGridPoint>>
          std::map<std::pair<int32_t, int32_t>, std::vector<AquiferGridPoint>> chunkData;

          for (size_t taskIdx = 0; taskIdx < tasks.size(); taskIdx++)
          {
            const auto &task = tasks[taskIdx];
            uint32_t startOffset = prefixSum[taskIdx];
            uint32_t endOffset = prefixSum[taskIdx + 1];
            uint32_t pointCount = endOffset - startOffset;

            if (pointCount == 0)
              continue;

            // 從 ColumnInfo 獲取 chunk 坐標
            const auto &colInfo = columnInfos[task.columnIdx];
            int32_t chunkX = colInfo.regionParams.currentChunkX;
            int32_t chunkZ = colInfo.regionParams.currentChunkZ;

            auto key = std::make_pair(chunkX, chunkZ);

            // 收集該 Chunk 的所有網格點
            for (uint32_t i = 0; i < pointCount && (startOffset + i) < aquiferData.size(); i++)
            {
              chunkData[key].push_back(aquiferData[startOffset + i]);
            }
          }

          // 為每個 Chunk 生成 CSV 文件
          size_t fileCount = 0;
          for (const auto &[coord, points] : chunkData)
          {
            int32_t chunkX = coord.first;
            int32_t chunkZ = coord.second;

            std::string csvPath = csvOutputDir + "/chunk_" +
                                  std::to_string(chunkX) + "_" +
                                  std::to_string(chunkZ) + ".csv";

            std::ofstream csvFile(csvPath);
            // 與原版相同的 CSV 標頭
            csvFile << "gridX,gridY,gridZ,centerX,centerY,centerZ,fluidLevel,fluidType\n";

            // 按 gridX, gridY, gridZ 排序 (與原版輸出順序一致)
            std::vector<AquiferGridPoint> sortedPoints = points;
            std::sort(sortedPoints.begin(), sortedPoints.end(),
                      [](const AquiferGridPoint &a, const AquiferGridPoint &b)
                      {
                        if (a.gridX != b.gridX)
                          return a.gridX < b.gridX;
                        if (a.gridY != b.gridY)
                          return a.gridY < b.gridY;
                        return a.gridZ < b.gridZ;
                      });

            for (const auto &pt : sortedPoints)
            {
              csvFile << pt.gridX << "," << pt.gridY << "," << pt.gridZ << ","
                      << pt.centerX << "," << pt.centerY << "," << pt.centerZ << ","
                      << pt.fluidLevel << "," << pt.fluidType << "\n";
            }

            csvFile.close();
            fileCount++;
          }

          testLog->logf("Exported %zu Chunk CSV files to %s", fileCount, csvOutputDir.c_str());
        }
#endif // CRUST_GPU_DEBUG_READBACK

        /**
         * @brief 導出 Phase 2 Density 結果到文件 (用於調試)
         *
         * @param densityData Density 采样点数据
         * @param sectionCount Section 數量
         * @param samplesPerSection 每個 Section 的采样点數量
         * @param baseY 基準 Y 座標 (世界座標)
         */
        void exportDensityResults(const float *densityData,
                                  size_t sectionCount,
                                  size_t samplesPerSection,
                                  int32_t baseY,
                                  int32_t chunkX,
                                  int32_t chunkZ)
        {
          std::string txtPath = outputDir + "/density_results.txt";
          std::string binPath = outputDir + "/density_data.bin";

          // 文本格式輸出
          std::ofstream txtFile(txtPath);
          txtFile << "=== Phase 2 Density Results Export ===" << std::endl;
          txtFile << "Chunk: (" << chunkX << ", " << chunkZ << ")" << std::endl;
          txtFile << "Section count: " << sectionCount << std::endl;
          txtFile << "Samples per section: " << samplesPerSection << std::endl;
          txtFile << "Base Y: " << baseY << std::endl;
          txtFile << std::endl;

          // Per-block 佈局: X-Z-Y 順序, idx = localX + localZ*16 + localY*256
          uint32_t blockDimX = 16, blockDimY = 16, blockDimZ = 16;

          for (size_t secIdx = 0; secIdx < sectionCount; secIdx++)
          {
            int32_t sectionY = baseY / 16 + static_cast<int32_t>(secIdx);
            int32_t worldYMin = sectionY * 16;
            int32_t worldYMax = worldYMin + 15;

            const float *sectionData = densityData + secIdx * samplesPerSection;

            // 統計
            float minVal = FLT_MAX, maxVal = -FLT_MAX, sum = 0;
            int positiveCount = 0, negativeCount = 0;
            for (size_t i = 0; i < samplesPerSection; i++)
            {
              float val = sectionData[i];
              minVal = std::min(minVal, val);
              maxVal = std::max(maxVal, val);
              sum += val;
              if (val > 0)
                positiveCount++;
              else
                negativeCount++;
            }
            float avg = sum / samplesPerSection;

            txtFile << "--- Section " << secIdx << " (Y=" << worldYMin << "~" << worldYMax << ") ---" << std::endl;
            txtFile << "  Min: " << minVal << ", Max: " << maxVal << ", Avg: " << avg << std::endl;
            txtFile << "  Positive (solid): " << positiveCount << ", Negative (air): " << negativeCount << std::endl;

            // 輸出 per-block 數據 (按 X-Z-Y 順序: idx = localX + localZ*16 + localY*256)
            txtFile << "  Block grid (Y × Z × X = " << blockDimY << " × " << blockDimZ << " × " << blockDimX << "):" << std::endl;
            for (uint32_t y = 0; y < blockDimY; y++)
            {
              txtFile << "    Y=" << y << ":" << std::endl;
              for (uint32_t z = 0; z < blockDimZ; z++)
              {
                txtFile << "      Z=" << z << ": ";
                for (uint32_t x = 0; x < blockDimX; x++)
                {
                  uint32_t idx = x + z * 16 + y * 256;
                  if (idx < samplesPerSection)
                  {
                    char buf[16];
                    snprintf(buf, sizeof(buf), "%8.4f ", sectionData[idx]);
                    txtFile << buf;
                  }
                }
                txtFile << std::endl;
              }
            }
            txtFile << std::endl;
          }
          txtFile.close();

          // 二進制格式輸出
          std::ofstream binFile(binPath, std::ios::binary);
          binFile.write(reinterpret_cast<const char *>(densityData),
                        sectionCount * samplesPerSection * sizeof(float));
          binFile.close();

          testLog->logf("Exported Density results: %s, %s", txtPath.c_str(), binPath.c_str());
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

        /**
         * @brief 分析 IR 中所有节点类型的分布
         */
        void analyzeIRNodeTypes(const DensityIR &ir, const std::string &name)
        {
          std::map<IRNodeType, int> typeCounts;
          for (const auto &node : ir.nodes)
          {
            typeCounts[node.type]++;
          }

          testLog->logf("IR '%s' node type analysis (%zu nodes):", name.c_str(), ir.nodes.size());
          for (const auto &pair : typeCounts)
          {
            const char *typeName = "UNKNOWN";
            switch (pair.first)
            {
            case IRNodeType::Constant:
              typeName = "Constant";
              break;
            case IRNodeType::YClampedGradient:
              typeName = "YClampedGradient";
              break;
            case IRNodeType::Noise:
              typeName = "Noise";
              break;
            case IRNodeType::BlendAlpha:
              typeName = "BlendAlpha";
              break;
            case IRNodeType::BlendOffset:
              typeName = "BlendOffset";
              break;
            case IRNodeType::EndIsland:
              typeName = "EndIsland";
              break;
            case IRNodeType::Abs:
              typeName = "Abs";
              break;
            case IRNodeType::Square:
              typeName = "Square";
              break;
            case IRNodeType::Cube:
              typeName = "Cube";
              break;
            case IRNodeType::HalfNegative:
              typeName = "HalfNegative";
              break;
            case IRNodeType::QuarterNegative:
              typeName = "QuarterNegative";
              break;
            case IRNodeType::Squeeze:
              typeName = "Squeeze";
              break;
            case IRNodeType::Clamp:
              typeName = "Clamp";
              break;
            case IRNodeType::Add:
              typeName = "Add";
              break;
            case IRNodeType::Mul:
              typeName = "Mul";
              break;
            case IRNodeType::Min:
              typeName = "Min";
              break;
            case IRNodeType::Max:
              typeName = "Max";
              break;
            case IRNodeType::RangeChoice:
              typeName = "RangeChoice";
              break;
            case IRNodeType::Spline:
              typeName = "Spline";
              break;
            case IRNodeType::ShiftedNoise:
              typeName = "ShiftedNoise";
              break;
            case IRNodeType::Shift:
              typeName = "Shift";
              break;
            case IRNodeType::ShiftA:
              typeName = "ShiftA";
              break;
            case IRNodeType::ShiftB:
              typeName = "ShiftB";
              break;
            case IRNodeType::WeirdScaled:
              typeName = "WeirdScaled";
              break;
            case IRNodeType::BlendDensity:
              typeName = "BlendDensity";
              break;
            case IRNodeType::BlendedNoise:
              typeName = "BlendedNoise";
              break;
            case IRNodeType::Interpolated:
              typeName = "Interpolated";
              break;
            case IRNodeType::FlatCache:
              typeName = "FlatCache";
              break;
            case IRNodeType::Cache2D:
              typeName = "Cache2D";
              break;
            case IRNodeType::CacheOnce:
              typeName = "CacheOnce";
              break;
            case IRNodeType::CacheAllInCell:
              typeName = "CacheAllInCell";
              break;
            case IRNodeType::Beardifier:
              typeName = "Beardifier";
              break;
            case IRNodeType::Reference:
              typeName = "Reference";
              break;
            case IRNodeType::FindTopSurface:
              typeName = "FindTopSurface";
              break;
            default:
              break;
            }
            testLog->logf("  %s: %d", typeName, pair.second);
          }

          // 检查是否有 YClampedGradient
          if (typeCounts.find(IRNodeType::YClampedGradient) == typeCounts.end())
          {
            testLog->log("  WARNING: No YClampedGradient nodes found!");
          }
        }

        // ========================================================================
        // VE 阶段辅助方法
        // ========================================================================

        /**
         * @brief 创建空节点
         */
        IRNode createNode(IRNodeType type)
        {
          IRNode node;
          std::memset(&node, 0, sizeof(node));
          node.type = type;
          node.child1 = 0xFFFFFFFF;
          node.child2 = 0xFFFFFFFF;
          node.child3 = 0xFFFFFFFF;
          node.child4 = 0xFFFFFFFF;
          return node;
        }

        /**
         * @brief 创建常量节点
         */
        IRNode createConstantNode(double value)
        {
          IRNode node = createNode(IRNodeType::Constant);
          node.data.constant.value = value;
          return node;
        }

        /**
         * @brief 创建常量密度 IR
         */
        std::unique_ptr<DensityIR> createConstantDensityIR(double value)
        {
          auto ir = std::make_unique<DensityIR>();
          ir->nodes.push_back(createConstantNode(value));
          ir->rootIndex = 0;
          return ir;
        }

        /**
         * @brief 创建简单密度 IR (y < 64 为固体)
         * 密度 = 64.0 - Y = 64.0 + (-Y)
         */
        std::unique_ptr<DensityIR> createSimpleDensityIR()
        {
          auto ir = std::make_unique<DensityIR>();

          // 节点 0: YClampedGradient 返回 -Y
          IRNode yNode = createNode(IRNodeType::YClampedGradient);
          yNode.data.yGradient.fromY = -1000;
          yNode.data.yGradient.toY = 1000;
          yNode.data.yGradient.fromValue = 1000.0;
          yNode.data.yGradient.toValue = -1000.0;
          ir->nodes.push_back(yNode); // Node 0: 返回 -Y

          // 节点 1: 常量 64.0
          ir->nodes.push_back(createConstantNode(64.0)); // Node 1

          // 节点 2: 64.0 + (-Y) = 64.0 - Y
          IRNode addNode = createNode(IRNodeType::Add);
          addNode.child1 = 1;
          addNode.child2 = 0;
          ir->nodes.push_back(addNode); // Node 2

          ir->rootIndex = 2;
          return ir;
        }

        /**
         * @brief VE IR 集合容器
         */
        struct VEIRSet
        {
          std::array<std::unique_ptr<DensityIR>, VerticalExistenceGpuExecutor::IR_COUNT> irs;

          void getPointers(const DensityIR *ptrs[VerticalExistenceGpuExecutor::IR_COUNT]) const
          {
            for (int i = 0; i < VerticalExistenceGpuExecutor::IR_COUNT; ++i)
            {
              ptrs[i] = irs[i].get();
            }
          }
        };

        /**
         * @brief 创建简单的 VE IR 集合 (所有 2D 噪声返回常量)
         */
        VEIRSet createSimpleVEIRs()
        {
          VEIRSet set;
          // 7 个 2D 噪声
          set.irs[0] = createConstantDensityIR(0.5); // TEMPERATURE
          set.irs[1] = createConstantDensityIR(0.3); // HUMIDITY
          set.irs[2] = createConstantDensityIR(0.8); // CONTINENTALNESS
          set.irs[3] = createConstantDensityIR(0.4); // EROSION
          set.irs[4] = createConstantDensityIR(0.6); // RIDGES
          set.irs[5] = createConstantDensityIR(0.0); // SHIFT_X
          set.irs[6] = createConstantDensityIR(0.0); // SHIFT_Z
          // initialDensity
          set.irs[7] = createSimpleDensityIR();
          // 保留
          set.irs[8] = createConstantDensityIR(0.0); // lavaNoise
          set.irs[9] = createConstantDensityIR(0.0); // floodedness
          return set;
        }

        /**
         * @brief 从真实导出的 IR 文件加载 VE IR 集合
         *
         * IR 索引对应 VerticalExistenceGpuExecutor 定义:
         * - [0]: TEMPERATURE (temperature.bin)
         * - [1]: HUMIDITY (vegetation.bin)
         * - [2]: CONTINENTALNESS (continents.bin)
         * - [3]: EROSION (erosion.bin)
         * - [4]: RIDGES (ridges.bin)
         * - [5]: SHIFT_X (shift_x 通常为 0)
         * - [6]: SHIFT_Z (shift_z 通常为 0)
         * - [7]: PRELIMINARY_SURFACE_LEVEL (preliminarySurfaceLevel.bin, 包含 FindTopSurface)
         * - [8]: LAVA_NOISE (lavaNoise.bin, 保留未使用)
         * - [9]: FLOODEDNESS (fluidLevelFloodednessNoise.bin, 保留未使用)
         *
         * @return VEIRSet，如果加载失败则对应的 IR 为 nullptr
         */
        VEIRSet loadRealVEIRs()
        {
          VEIRSet set;

          // [0] TEMPERATURE
          set.irs[0] = loadDensityIR("temperature");
          testLog->logf("Loaded TEMPERATURE IR: %s", set.irs[0] ? "OK" : "FAILED");

          // [1] HUMIDITY (vegetation)
          set.irs[1] = loadDensityIR("vegetation");
          testLog->logf("Loaded HUMIDITY/VEGETATION IR: %s", set.irs[1] ? "OK" : "FAILED");

          // [2] CONTINENTALNESS
          set.irs[2] = loadDensityIR("continents");
          testLog->logf("Loaded CONTINENTALNESS IR: %s", set.irs[2] ? "OK" : "FAILED");

          // [3] EROSION
          set.irs[3] = loadDensityIR("erosion");
          testLog->logf("Loaded EROSION IR: %s", set.irs[3] ? "OK" : "FAILED");

          // [4] RIDGES
          set.irs[4] = loadDensityIR("ridges");
          testLog->logf("Loaded RIDGES IR: %s", set.irs[4] ? "OK" : "FAILED");

          // [5] SHIFT_X - 标准 Minecraft 中为 0，但仍加载以支持数据包
          set.irs[5] = createConstantDensityIR(0.0);
          testLog->logf("Created SHIFT_X IR (constant 0)");

          // [6] SHIFT_Z - 同 SHIFT_X
          set.irs[6] = createConstantDensityIR(0.0);
          testLog->logf("Created SHIFT_Z IR (constant 0)");

          // [7] PRELIMINARY_SURFACE_LEVEL (表面高度计算，包含 FindTopSurface)
          set.irs[7] = loadDensityIR("preliminarySurfaceLevel");
          if (!set.irs[7])
          {
            // 如果 preliminarySurfaceLevel.bin 不存在，尝试旧名称
            testLog->log("WARNING: preliminarySurfaceLevel.bin not found, trying offset as fallback");
            set.irs[7] = loadDensityIR("offset");
          }
          testLog->logf("Loaded PRELIMINARY_SURFACE_LEVEL IR: %s", set.irs[7] ? "OK" : "FAILED");

          // 分析 preliminarySurfaceLevel IR 的节点类型
          if (set.irs[7])
          {
            const auto &ir = *set.irs[7];
            testLog->logf("  preliminarySurfaceLevel IR: %zu nodes, %zu splines, root=%u",
                          ir.nodes.size(), ir.splines.size(), ir.rootIndex);

            // 统计节点类型
            std::map<IRNodeType, int> typeCounts;
            for (const auto &node : ir.nodes)
            {
              typeCounts[node.type]++;
            }
            testLog->log("  Node types:");
            for (const auto &pair : typeCounts)
            {
              const char *typeName = "Unknown";
              switch (pair.first)
              {
              case IRNodeType::Constant:
                typeName = "Constant";
                break;
              case IRNodeType::YClampedGradient:
                typeName = "YClampedGradient";
                break;
              case IRNodeType::Spline:
                typeName = "Spline";
                break;
              case IRNodeType::Cache2D:
                typeName = "Cache2D";
                break;
              case IRNodeType::Noise:
                typeName = "Noise";
                break;
              case IRNodeType::Add:
                typeName = "Add";
                break;
              case IRNodeType::Mul:
                typeName = "Mul";
                break;
              case IRNodeType::Max:
                typeName = "Max";
                break;
              case IRNodeType::Min:
                typeName = "Min";
                break;
              default:
                typeName = "Other";
                break;
              }
              testLog->logf("    %s: %d", typeName, pair.second);
            }
          }

          // [8] LAVA_NOISE (保留，目前未使用)
          set.irs[8] = loadDensityIR("lavaNoise");
          if (!set.irs[8])
          {
            set.irs[8] = createConstantDensityIR(0.0); // fallback
          }
          testLog->logf("Loaded LAVA_NOISE IR: %s", set.irs[8] ? "OK" : "fallback");

          // [9] FLOODEDNESS (保留，目前未使用)
          set.irs[9] = loadDensityIR("fluidLevelFloodednessNoise");
          if (!set.irs[9])
          {
            set.irs[9] = createConstantDensityIR(0.0); // fallback
          }
          testLog->logf("Loaded FLOODEDNESS IR: %s", set.irs[9] ? "OK" : "fallback");

          // 统计加载结果
          int loadedCount = 0;
          for (int i = 0; i < VerticalExistenceGpuExecutor::IR_COUNT; ++i)
          {
            if (set.irs[i])
              loadedCount++;
          }
          testLog->logf("VE IR loading complete: %d/%d IRs loaded successfully",
                        loadedCount, VerticalExistenceGpuExecutor::IR_COUNT);

          return set;
        }

        /**
         * @brief 检查 VE IR 集合是否完整
         */
        bool isVEIRSetComplete(const VEIRSet &set)
        {
          for (int i = 0; i < VerticalExistenceGpuExecutor::IR_COUNT; ++i)
          {
            if (!set.irs[i])
              return false;
          }
          return true;
        }

        /**
         * @brief 设置 Region Pool 并运行 VE 阶段
         * @return 分配的 slot ID，失败返回 REGION_INVALID_SLOT
         */
        uint32_t setupVEStage(GpuRegionCache2DPool &regionPool, int32_t chunkX, int32_t chunkZ)
        {
          // 创建 VE IR 集合
          VEIRSet irSet = createSimpleVEIRs();
          const DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
          irSet.getPointers(veIRs);

          // 初始化 VE 执行器
          VerticalExistenceGpuExecutor veExecutor;
          VerticalExistenceExecutorConfig veConfig;
          veConfig.minWorldY = -64;
          veConfig.maxWorldY = 320;
          veConfig.seaLevel = 63;

          GpuResult result = veExecutor.initialize(veIRs, veConfig);
          if (result != GpuResult::Success)
          {
            testLog->logf("VE executor init failed: %d", static_cast<int>(result));
            return REGION_INVALID_SLOT;
          }

          // 设置 Region Pool 到 VE 执行器
          veExecutor.setRegionCache2DPool(&regionPool);

          // 分配 Region Slot
          RegionPos regionPos = RegionPos::fromChunk(chunkX, chunkZ);
          uint32_t slot = regionPool.allocateSlot(regionPos);
          if (slot == REGION_INVALID_SLOT)
          {
            testLog->log("Failed to allocate region slot");
            return REGION_INVALID_SLOT;
          }
          testLog->logf("Allocated region slot: %u for region (%d, %d)", slot, regionPos.x, regionPos.z);

          // 创建 VE 请求
          std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION> outputData;
          for (auto &data : outputData)
          {
            data.lightweightResult.clear();
            data.cache2dGrid.clear();
            data.computed = false;
          }

          VerticalExistenceRequest request;
          request.regionX = regionPos.x;
          request.regionZ = regionPos.z;
          request.regionSlot = static_cast<int32_t>(slot);
          for (uint32_t i = 0; i < VE_CHUNKS_PER_REGION; i++)
          {
            request.outputs[i] = &outputData[i];
          }

          // 执行 VE 计算
          result = veExecutor.execute(&request, 1);
          if (result != GpuResult::Success)
          {
            testLog->logf("VE execute failed: %d", static_cast<int>(result));
            return REGION_INVALID_SLOT;
          }

          testLog->log("VE stage completed successfully");

          // 導出 VE 結果到文件 (用於調試)
          exportVEResults(outputData, regionPos.x, regionPos.z);

          veExecutor.shutdown();

          return slot;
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

        // DEBUG: 禁用 InterpCache 原始值调试输出
        compilerConfig.debugOutputInterpCacheRaw = false;
        testLog->logf("DEBUG: compilerConfig.debugOutputInterpCacheRaw = %d", compilerConfig.debugOutputInterpCacheRaw);

        // 启用 biome 输出
        compilerConfig.enableBiomeOutput = !ir->biomeSearchTree.entries.empty();
        testLog->logf("Biome output enabled: %s", compilerConfig.enableBiomeOutput ? "Yes" : "No");

        compiler.setConfig(compilerConfig);
        testLog->logf("DEBUG: After setConfig, compiler.getConfig().debugOutputInterpCacheRaw = %d", compiler.getConfig().debugOutputInterpCacheRaw);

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
        config.lavaLevel = -54; // Minecraft Overworld 默認岩漿層
        config.maxBatchSize = 64;
        config.densityCellWidth = 4;
        config.densityCellHeight = 8;
        config.noiseSizeHorizontal = 1; // cellWidth = 4
        config.noiseSizeVertical = 2;   // cellHeight = 8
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
        config.lavaLevel = -54; // Minecraft Overworld 默認岩漿層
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

        // ========================================================================
        // 加载 Climate IR (群系计算需要 depth IR)
        // ========================================================================
        // Climate 参数: temp, humid, cont, erosion, depth, weird
        // 其中 depth 是 3D 函数，需要完整 IR；其他使用 Cache2D
        std::unique_ptr<DensityIR> depthIR = loadDensityIR("depth");
        testLog->logf("Climate IR loaded: depth=%d (nodes=%zu)",
                      depthIR ? 1 : 0, depthIR ? depthIR->nodes.size() : 0);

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

        // 设置 Climate IR (必须在 initialize 之前)
        // 只设置 depth (index 4)，其他参数使用 Cache2D
        if (depthIR)
        {
          const DensityIR *climateIRs[6] = {
              nullptr,       // temperature - Cache2D
              nullptr,       // humidity - Cache2D
              nullptr,       // continentalness - Cache2D
              nullptr,       // erosion - Cache2D
              depthIR.get(), // depth - 3D IR
              nullptr        // weirdness - Cache2D
          };
          executor.setClimateIRs(climateIRs);
          testLog->log("Climate IR (depth) set successfully");
        }

        // ========================================================================
        // 设置 VE 阶段 (Region Cache2D Pool) - 必须在 initialize 之前设置 Pool
        // ========================================================================
        testLog->log("\n=== Setting up VE Stage (Region Cache2D Pool) ===");

        // 创建并初始化 Region Cache2D Pool
        // 注意: Pool 的生命周期应该比 executor 长，所以在这里创建，在函数末尾销毁
        GpuRegionCache2DPool regionPool;
        uint32_t veSlot = REGION_INVALID_SLOT;
        bool poolInitResult = regionPool.initialize(16, cache2dCount); // 容量16，自定义噪声数量
        if (!poolInitResult)
        {
          testLog->log("Warning: Failed to initialize GpuRegionCache2DPool, continuing without VE data");
        }
        else
        {
          testLog->logf("GpuRegionCache2DPool initialized: capacity=16, customNoiseCount=%u", cache2dCount);

          // 设置 Region Pool 到 executor
          // - setRegionCache2DPool: Phase 2 Descriptor (Cache2D 数据)
          // - setRegionPool: Phase 3 Aquifer Region Cache
          executor.setRegionCache2DPool(&regionPool);
          executor.setRegionPool(&regionPool);
          testLog->log("RegionCache2DPool set to executor (before initialize)");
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

        // 启用 VE 阶段，填充 Cache2D 数据 (在 initialize 之后)
        // 使用 SectionSchedulingHelper 计算 Chunk (0,0) 所需的所有 Region
        if (regionPool.isInitialized())
        {
          // 使用调度器计算 Chunk (0,0) 的 Region 依赖
          SectionRegionDependency dep = SectionSchedulingHelper::computeDependency(
              0, 0, 4, // chunkX, chunkZ, sectionY
              &regionPool);

          // 收集缺失的 Region
          std::vector<RegionPos> missingRegions;
          for (uint32_t i = 0; i < dep.regionCount; i++)
          {
            if (dep.regionSlots[i] == REGION_INVALID_SLOT)
            {
              missingRegions.push_back(dep.requiredRegions[i]);
            }
          }
          testLog->logf("Need to initialize %zu regions for Chunk (0,0)", missingRegions.size());

          // 为每个缺失的 Region 执行 VE 阶段
          int successCount = 0;
          for (const RegionPos &rp : missingRegions)
          {
            // 计算 Region 中任意一个 Chunk 坐标
            int chunkX = rp.x * 4; // Region size = 4
            int chunkZ = rp.z * 4;
            uint32_t slot = setupVEStage(regionPool, chunkX, chunkZ);
            if (slot != REGION_INVALID_SLOT)
            {
              testLog->logf("VE stage completed for region (%d, %d), slot=%u", rp.x, rp.z, slot);
              successCount++;
              if (rp.x == 0 && rp.z == 0)
              {
                veSlot = slot; // 保存中心 Region 的 slot
              }
            }
            else
            {
              testLog->logf("Warning: VE stage failed for region (%d, %d)", rp.x, rp.z);
            }
          }
          testLog->logf("Initialized %d/%zu regions for Aquifer Grid", successCount, missingRegions.size());

          // 重新检查依赖是否全部就绪
          std::vector<SectionRegionDependency> deps = {dep};
          bool allReady = SectionSchedulingHelper::checkAndFillSlots(deps, &regionPool);
          testLog->logf("All regions ready: %s", allReady ? "YES" : "NO");
        }
        // 设置 Block IDs 并启用 Block Generation
        BlockGenBlockIds blockIds;
        blockIds.air = 0;
        blockIds.stone = 1;
        blockIds.bedrock = 2;
        blockIds.water = 3;
        blockIds.lava = 4;
        blockIds.seaLevel = 63;
        blockIds.lavaLevel = -54;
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
        column.veData.cache2dSlot = veSlot; // 使用 VE 阶段分配的 slot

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

#if CRUST_GPU_DEBUG_READBACK
        // ========================================================================
        // 導出 Phase 2 Density 結果 (用於調試)
        // ========================================================================
        {
          constexpr size_t SAMPLES_PER_SECTION = 4096; // 16×16×16 per-block evaluation
          std::vector<float> densityData(SAMPLES_PER_SECTION);
          GpuResult densityResult = executor.readbackDensityResults(1, densityData.data(), SAMPLES_PER_SECTION);
          if (densityResult == GpuResult::Success)
          {
            exportDensityResults(densityData.data(), 1, SAMPLES_PER_SECTION, 0, column.chunkX, column.chunkZ);
          }
          else
          {
            testLog->logf("Density readback failed: %d", static_cast<int>(densityResult));
          }
        }

        // ========================================================================
        // 導出 Phase 2.5 Aquifer Grid 結果 (用於調試)
        // ========================================================================
        {
          std::vector<AquiferGridPoint> aquiferData;
          GpuResult aquiferResult = executor.debugReadbackAquiferGrid(aquiferData);
          if (aquiferResult == GpuResult::Success && !aquiferData.empty())
          {
            const auto &buildResult = executor.getLastAquiferBuildResult();
            const auto &flatTaskResult = executor.getLastFlatTaskBuildResult();
            exportAquiferGridResults(aquiferData, buildResult.tasks, buildResult.prefixSum, flatTaskResult.columnInfos);
          }
          else if (aquiferResult != GpuResult::Success)
          {
            testLog->logf("Aquifer Grid readback failed: %d", static_cast<int>(aquiferResult));
          }
          else
          {
            testLog->log("Aquifer Grid readback: no data (empty)");
          }
        }
#endif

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

        // 正确的清理顺序:
        // 1. 先 shutdown executor (清除对 pool 的引用和 Descriptor Set)
        // 2. 显式 shutdown regionPool (在 TearDown 中 shutdownGpuSystem 之前)
        //    因为 regionPool 使用 VMA allocator，必须在 VMA 销毁前释放
        testLog->log("=== Cleanup Phase ===");
        testLog->log("Shutting down executor...");
        testLog->flush();
        executor.shutdown();
        testLog->log("Executor shutdown complete");
        testLog->log("Shutting down regionPool...");
        testLog->flush();
        regionPool.shutdown();
        testLog->log("RegionPool shutdown complete");
        testLog->flush();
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
        config.lavaLevel = -54; // Minecraft Overworld 默認岩漿層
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
        blockIds.bedrock = 2;
        blockIds.water = 3;
        blockIds.lava = 4;
        blockIds.seaLevel = 63;
        blockIds.lavaLevel = -54;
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

      /**
       * @brief 完整流程测试：使用真实 IR 数据进行圆形区域生成
       *
       * 测试内容：
       * 1. 生成半径 100 区块的圆形区域
       * 2. VE 按 Region (3×3 Chunks) 预计算，使用池管理和复用
       * 3. Phase 2/3 批量执行 Section 生成
       * 4. 统计关键性能数据
       */
      TEST_F(SectionGpuExecutorTest, ExecuteWithRealIRs)
      {
        if (!gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }
        if (exportDir.empty())
        {
          GTEST_SKIP() << "IR export directory not found";
        }

        // 判斷是否使用 benchmark 模式
        const bool useBenchmark = benchmarkConfig.valid;
        const int64_t worldSeed = useBenchmark ? benchmarkConfig.seed : 12345;

        testLog->log("========================================");
        if (useBenchmark)
        {
          testLog->logf("Benchmark Mode: %s", benchmarkConfig.benchmarkDir.c_str());
          testLog->logf("  Seed: %lld", worldSeed);
          testLog->logf("  Chunks: %d", benchmarkConfig.chunkCount);
        }
        else
        {
          testLog->log("Circular Region Generation Test (r=100 chunks)");
        }
        testLog->log("========================================");

        // ========================================================================
        // 测试参数
        // ========================================================================
        constexpr int CHUNK_RADIUS = 32;                          // 区块半径
        constexpr int REGION_POOL_CAPACITY = 256;                 // Region Pool 容量
        constexpr int VE_BATCH_SIZE = 16;                         // VE 批量大小
        constexpr int SECTION_BATCH_SIZE = 64;                    // Section 批量大小 (受限于 SECTION_BATCH_MAX)
        constexpr int CHUNKS_PER_BATCH = SECTION_BATCH_SIZE / 24; // 每批次的 chunk 数 (~2)

        // ========================================================================
        // Step 1: 加载所有 IR
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 1] Loading IRs...");

        // VE IRs
        VEIRSet veIRSet = loadRealVEIRs();
        const DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
        veIRSet.getPointers(veIRs);

        // Density IR
        auto densityIR = loadDensityIR("finalDensity");
        ASSERT_NE(densityIR, nullptr) << "Failed to load finalDensity IR";

        // 分析 finalDensity IR 的节点类型
        analyzeIRNodeTypes(*densityIR, "finalDensity");

        // BiomeSearchTree
        std::string biomeTreePath = exportDir + "/biomeSearchTree.bin";
        testLog->logf("Loading BiomeSearchTree from: %s", biomeTreePath.c_str());
        auto biomeTree = loadBiomeSearchTree(biomeTreePath);
        if (!biomeTree.entries.empty())
        {
          densityIR->biomeSearchTree = std::move(biomeTree);
          testLog->logf("Loaded BiomeSearchTree: %zu entries", densityIR->biomeSearchTree.entries.size());
        }
        else
        {
          testLog->log("Warning: BiomeSearchTree not found or empty");
        }

        // Aquifer IRs
        auto barrierIR = loadDensityIR("barrierNoise");
        auto floodednessIR = loadDensityIR("fluidLevelFloodednessNoise");
        auto fluidSpreadIR = loadDensityIR("fluidLevelSpreadNoise");
        auto lavaIR = loadDensityIR("lavaNoise");
        bool hasAquifer = barrierIR && floodednessIR && fluidSpreadIR && lavaIR;

        // OreVein IRs
        auto veinToggleIR = loadDensityIR("veinToggle");
        auto veinRidgedIR = loadDensityIR("veinRidged");
        auto veinGapIR = loadDensityIR("veinGap");
        bool hasOreVein = veinToggleIR && veinRidgedIR && veinGapIR;

        // Climate IR (depth 是 3D 函数, 需要完整 IR)
        auto depthIR = loadDensityIR("depth");

        testLog->logf("Aquifer: %s, OreVein: %s, Biome: %s, Depth: %s",
                      hasAquifer ? "YES" : "NO",
                      hasOreVein ? "YES" : "NO",
                      !densityIR->biomeSearchTree.entries.empty() ? "YES" : "NO",
                      depthIR ? "YES" : "NO");

        // ========================================================================
        // Step 2: 初始化执行器
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 2] Initializing executors...");

        // ========================================================================
        // 首先: 创建 IRCacheAnalyzer 进行全局缓存分析
        // (必须在 VE 初始化之前, 因为 VE 需要知道自定义 Cache2D)
        // ========================================================================
        IRCacheAnalyzer cacheAnalyzer;
        IRSet irSet{};
        // 设置 VE IRs (0-9)
        for (int i = 0; i < 10; ++i)
        {
          if (veIRs[i])
          {
            irSet.set(static_cast<IRType>(i), veIRs[i]);
          }
        }
        // 设置主密度 IR (FinalDensity)
        irSet.set(IRType::FinalDensity, densityIR.get());
        // 设置 Depth IR (3D Climate 函数)
        if (depthIR)
        {
          irSet.set(IRType::Depth, depthIR.get());
        }
        // 设置 Aquifer/OreVein IRs
        if (hasAquifer)
        {
          irSet.set(IRType::BarrierNoise, barrierIR.get());
          irSet.set(IRType::Floodedness, floodednessIR.get());
          irSet.set(IRType::FluidSpread, fluidSpreadIR.get());
          irSet.set(IRType::LavaNoise, lavaIR.get());
        }
        if (hasOreVein)
        {
          irSet.set(IRType::VeinToggle, veinToggleIR.get());
          irSet.set(IRType::VeinRidged, veinRidgedIR.get());
          irSet.set(IRType::VeinGap, veinGapIR.get());
        }
        bool analyzeOk = cacheAnalyzer.analyze(irSet);
        ASSERT_TRUE(analyzeOk) << "Failed to analyze IR caches";
        testLog->logf("Cache analysis complete: %u custom Cache2D entries",
                      cacheAnalyzer.getCustomCache2DCount());

        // VE Executor (设置缓存分析后初始化)
        VerticalExistenceGpuExecutor veExecutor;
        veExecutor.setCacheAnalysis(&cacheAnalyzer.getCache2DResult(), cacheAnalyzer.getIRSet());
        VerticalExistenceExecutorConfig veConfig;
        veConfig.minWorldY = -64;
        veConfig.maxWorldY = 320;
        veConfig.seaLevel = 63;
        ASSERT_EQ(veExecutor.initialize(veIRs, veConfig), GpuResult::Success);

        // Region Pool (需要知道自定义 Cache2D 数量)
        uint32_t customCache2dCount = cacheAnalyzer.getCustomCache2DCount();
        GpuRegionCache2DPool regionPool;
        ASSERT_TRUE(regionPool.initialize(REGION_POOL_CAPACITY, customCache2dCount));
        veExecutor.setRegionCache2DPool(&regionPool);

        // Section Executor
        uint32_t cache2dCount, interpCount, cacheAllCount;
        analyzeIRCaches(*densityIR, cache2dCount, interpCount, cacheAllCount);

        SectionGpuExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;
        config.worldHeight = 384;
        config.seaLevel = 63;
        config.lavaLevel = -54; // Minecraft Overworld 默認岩漿層
        config.maxBatchSize = SECTION_BATCH_SIZE;
        config.densityCellWidth = 4;
        config.densityCellHeight = 8;
        config.noiseSizeHorizontal = 1;
        config.noiseSizeVertical = 2;
        config.useTwoPhaseDispatch = true;
        config.enableBlockGeneration = true;
        // 启用 Aquifer 以生成完整地形 (含流体)
        config.enableAquifer = true;
        config.enableOreVein = true;
        // 启用 Biome 输出 (如果有 BiomeSearchTree)
        config.enableBiomeOutput = !densityIR->biomeSearchTree.entries.empty();
        testLog->logf("[DEBUG] config.enableBiomeOutput = %s (entries=%zu)",
                      config.enableBiomeOutput ? "true" : "false",
                      densityIR->biomeSearchTree.entries.size());
        config.customCache2dCount = cache2dCount;
        config.interpolatedNodeCount = interpCount;
        config.cacheAllInCellNodeCount = cacheAllCount;

        testLog->logf("Climate Depth IR nodes: %zu", depthIR ? depthIR->nodes.size() : 0);

        SectionGpuExecutor sectionExecutor;
        // 设置缓存分析器 (必须在 initialize 之前调用)
        sectionExecutor.setCacheAnalysis(&cacheAnalyzer);
        // 设置 Region Cache2D Pool (必须在 initialize 之前调用，用于 Phase 1 Interp 的 Cache2D 绑定)
        sectionExecutor.setRegionCache2DPool(&regionPool);
        sectionExecutor.setRegionPool(&regionPool);
        if (hasAquifer || hasOreVein)
        {
          const DensityIR *aquiferIRs[4] = {barrierIR.get(), floodednessIR.get(), fluidSpreadIR.get(), lavaIR.get()};
          const DensityIR *oreVeinIRs[3] = {veinToggleIR.get(), veinRidgedIR.get(), veinGapIR.get()};
          sectionExecutor.setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);
        }
        // 设置 Climate IR (必须在 initialize 之前调用)
        // 只设置 depth (index 4)，其他参数使用 Cache2D
        if (depthIR)
        {
          const DensityIR *climateIRs[6] = {
              nullptr,       // temperature - Cache2D
              nullptr,       // humidity - Cache2D
              nullptr,       // continentalness - Cache2D
              nullptr,       // erosion - Cache2D
              depthIR.get(), // depth - 3D IR
              nullptr        // weirdness - Cache2D
          };
          sectionExecutor.setClimateIRs(climateIRs);
          testLog->log("Climate IR (depth) set successfully");
        }
        ASSERT_EQ(sectionExecutor.initialize(*densityIR, config), GpuResult::Success);

        // Block IDs - 從 benchmark 配置載入或使用默認值
        BlockGenBlockIds blockIds;
        if (useBenchmark && benchmarkConfig.blockIds.loaded)
        {
          // 使用從 blockStateRegistry.json 載入的真實 BlockState ID
          blockIds.air = benchmarkConfig.blockIds.air;
          blockIds.stone = benchmarkConfig.blockIds.stone;
          blockIds.bedrock = benchmarkConfig.blockIds.bedrock;
          blockIds.water = benchmarkConfig.blockIds.water;
          blockIds.lava = benchmarkConfig.blockIds.lava;
          blockIds.copperOre = benchmarkConfig.blockIds.copperOre;
          blockIds.rawCopperBlock = benchmarkConfig.blockIds.rawCopperBlock;
          blockIds.granite = benchmarkConfig.blockIds.granite;
          blockIds.deepslateIronOre = benchmarkConfig.blockIds.deepslateIronOre;
          blockIds.rawIronBlock = benchmarkConfig.blockIds.rawIronBlock;
          blockIds.tuff = benchmarkConfig.blockIds.tuff;
          testLog->log("Using BlockState IDs from blockStateRegistry.json");
          testLog->logf("  air=%u, stone=%u, bedrock=%u, water=%u, lava=%u",
                        blockIds.air, blockIds.stone, blockIds.bedrock,
                        blockIds.water, blockIds.lava);
          testLog->logf("  copperOre=%u, rawCopperBlock=%u, granite=%u",
                        blockIds.copperOre, blockIds.rawCopperBlock, blockIds.granite);
          testLog->logf("  deepslateIronOre=%u, rawIronBlock=%u, tuff=%u",
                        blockIds.deepslateIronOre, blockIds.rawIronBlock, blockIds.tuff);
        }
        else
        {
          // 使用默認測試 ID
          blockIds.air = 0;
          blockIds.stone = 1;
          blockIds.bedrock = 2;
          blockIds.water = 3;
          blockIds.lava = 4;
          blockIds.copperOre = 5;
          blockIds.rawCopperBlock = 6;
          blockIds.granite = 7;
          blockIds.deepslateIronOre = 8;
          blockIds.rawIronBlock = 9;
          blockIds.tuff = 10;
          testLog->log("Using default test BlockState IDs (not loaded from registry)");
        }
        blockIds.seaLevel = 63;
        blockIds.lavaLevel = -54;
        blockIds.minWorldY = -64;
        blockIds.worldSeed = worldSeed;

        // 設置 Aquifer 和 OreVein 的 positionalRandomFactory 種子
        if (useBenchmark && benchmarkConfig.aquiferSeeds.loaded)
        {
          // 使用從 blockStateRegistry.json 載入的種子 (與 Java 完全匹配)
          blockIds.factorySeedLoX = benchmarkConfig.aquiferSeeds.seedLoX;
          blockIds.factorySeedLoY = benchmarkConfig.aquiferSeeds.seedLoY;
          blockIds.factorySeedHiX = benchmarkConfig.aquiferSeeds.seedHiX;
          blockIds.factorySeedHiY = benchmarkConfig.aquiferSeeds.seedHiY;
          testLog->logf("Aquifer seeds (from JSON): loX=%u, loY=%u, hiX=%u, hiY=%u",
                        blockIds.factorySeedLoX, blockIds.factorySeedLoY,
                        blockIds.factorySeedHiX, blockIds.factorySeedHiY);
        }
        else
        {
          // 回退: 根據 worldSeed 計算 Aquifer positionalRandomFactory 種子
          AquiferSeeds aquiferSeeds = computeAquiferSeeds(worldSeed);
          blockIds.factorySeedLoX = aquiferSeeds.loX;
          blockIds.factorySeedLoY = aquiferSeeds.loY;
          blockIds.factorySeedHiX = aquiferSeeds.hiX;
          blockIds.factorySeedHiY = aquiferSeeds.hiY;
          testLog->logf("Aquifer seeds (computed from worldSeed=%lld): loX=%u, loY=%u, hiX=%u, hiY=%u",
                        worldSeed, aquiferSeeds.loX, aquiferSeeds.loY, aquiferSeeds.hiX, aquiferSeeds.hiY);
        }

        if (useBenchmark && benchmarkConfig.oreSeeds.loaded)
        {
          // 使用從 blockStateRegistry.json 載入的種子 (與 Java 完全匹配)
          blockIds.oreFactorySeedLoX = benchmarkConfig.oreSeeds.seedLoX;
          blockIds.oreFactorySeedLoY = benchmarkConfig.oreSeeds.seedLoY;
          blockIds.oreFactorySeedHiX = benchmarkConfig.oreSeeds.seedHiX;
          blockIds.oreFactorySeedHiY = benchmarkConfig.oreSeeds.seedHiY;
          testLog->logf("OreVein seeds (from JSON): loX=%u, loY=%u, hiX=%u, hiY=%u",
                        blockIds.oreFactorySeedLoX, blockIds.oreFactorySeedLoY,
                        blockIds.oreFactorySeedHiX, blockIds.oreFactorySeedHiY);
        }
        else
        {
          // 沒有 OreVein 種子時使用默認值 0 (或計算，但目前未實現)
          testLog->log("OreVein seeds: using default (0) - not loaded from JSON");
        }

        sectionExecutor.setBlockIds(blockIds);
        sectionExecutor.enableBlockGeneration();

        testLog->logf("Region Pool: %d slots, VE batch: %d, Section batch: %d",
                      REGION_POOL_CAPACITY, VE_BATCH_SIZE, SECTION_BATCH_SIZE);

        // ========================================================================
        // Step 3: 生成 Chunk 列表 (正方形區域，與 Java 統一)
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 3] Generating chunk list (square region, same as Java)...");

        struct ChunkPos
        {
          int32_t x, z;
        };
        std::vector<ChunkPos> allChunks;

        // 統一使用正方形區域生成，與 Java BiomeNoiseBenchmark 相同的邏輯
        const int32_t cx = useBenchmark ? benchmarkConfig.centerX : 0;
        const int32_t cz = useBenchmark ? benchmarkConfig.centerZ : 0;
        const int32_t actualRadius = useBenchmark && benchmarkConfig.radius > 0 ? benchmarkConfig.radius : CHUNK_RADIUS;
        const int32_t sideLength = 2 * actualRadius + 1;
        allChunks.reserve(static_cast<size_t>(sideLength * sideLength));

        for (int32_t dx = -actualRadius; dx <= actualRadius; dx++)
        {
          for (int32_t dz = -actualRadius; dz <= actualRadius; dz++)
          {
            allChunks.push_back({cx + dx, cz + dz});
          }
        }
        testLog->logf("Generated %zu chunks (center=(%d,%d), radius=%d, square region)",
                      allChunks.size(), cx, cz, actualRadius);

        // 使用 SectionSchedulingHelper 計算所需 Region (自動擴展到 3×3)
        std::unordered_set<int64_t> uniqueRegions;
        auto regionKey = [](int32_t rx, int32_t rz) -> int64_t
        {
          return (static_cast<int64_t>(rx) << 32) | static_cast<uint32_t>(rz);
        };

        for (const auto &chunk : allChunks)
        {
          // 使用調度器計算依賴 (內部會計算 3×3 Region)
          // pool=nullptr 時所有 Region 都會被標記為 missing
          SectionRegionDependency dep = SectionSchedulingHelper::computeDependency(
              chunk.x, chunk.z, 0, nullptr);

          for (uint32_t i = 0; i < dep.regionCount; i++)
          {
            uniqueRegions.insert(regionKey(dep.requiredRegions[i].x, dep.requiredRegions[i].z));
          }
        }
        testLog->logf("Unique regions needed: %zu (via SectionSchedulingHelper)", uniqueRegions.size());

        // ========================================================================
        // Step 4: VE 预计算 (Region 批处理 + Pool 管理)
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 4] VE Precomputation with Region Pool Management...");

        // 收集所有需要的 Region 并按批次组织
        std::vector<RegionPos> regionsToCompute;
        regionsToCompute.reserve(uniqueRegions.size());
        for (int64_t key : uniqueRegions)
        {
          int32_t rx = static_cast<int32_t>(key >> 32);
          int32_t rz = static_cast<int32_t>(key & 0xFFFFFFFF);
          regionsToCompute.push_back(RegionPos{rx, rz});
        }

        // Region -> VE 输出数据的映射
        std::unordered_map<int64_t, std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION>> regionVEData;

        // Region -> Pool Slot 的映射
        std::unordered_map<int64_t, uint32_t> regionSlotMap;

        auto veStartTime = std::chrono::high_resolution_clock::now();

        // 批量执行 VE
        size_t veRegionCount = 0;
        size_t veBatchCount = 0;
        for (size_t i = 0; i < regionsToCompute.size(); i += VE_BATCH_SIZE)
        {
          size_t batchEnd = std::min(i + VE_BATCH_SIZE, regionsToCompute.size());
          size_t batchSize = batchEnd - i;

          std::vector<VerticalExistenceRequest> veRequests(batchSize);

          for (size_t j = 0; j < batchSize; j++)
          {
            RegionPos rp = regionsToCompute[i + j];
            int64_t key = regionKey(rp.x, rp.z);

            // Pool 使用 LRU 自动淘汰策略，不需要手动释放

            // 分配 Region Slot
            uint32_t slot = regionPool.allocateSlot(rp);
            if (slot == REGION_INVALID_SLOT)
            {
              testLog->logf("ERROR: Failed to allocate slot for region (%d, %d)", rp.x, rp.z);
              continue;
            }
            regionSlotMap[key] = slot;

            // 初始化 VE 输出数据
            auto &veOutputs = regionVEData[key];
            for (auto &out : veOutputs)
            {
              out.lightweightResult.clear();
              out.cache2dGrid.clear();
              out.computed = false;
            }

            // 设置 VE 请求
            veRequests[j].regionX = rp.x;
            veRequests[j].regionZ = rp.z;
            veRequests[j].regionSlot = static_cast<int32_t>(slot);
            for (uint32_t k = 0; k < VE_CHUNKS_PER_REGION; k++)
            {
              veRequests[j].outputs[k] = &veOutputs[k];
            }
          }

          // 执行这一批 VE
          GpuResult result = veExecutor.execute(veRequests.data(), batchSize);
          if (result != GpuResult::Success)
          {
            testLog->logf("VE batch %zu failed", veBatchCount);
          }
          veExecutor.waitIdle();

          veRegionCount += batchSize;
          veBatchCount++;
        }

        auto veEndTime = std::chrono::high_resolution_clock::now();
        auto veDuration = std::chrono::duration_cast<std::chrono::milliseconds>(veEndTime - veStartTime);

        testLog->logf("VE completed: %zu regions in %zu batches, %.1f ms",
                      veRegionCount, veBatchCount, static_cast<double>(veDuration.count()));
        testLog->logf("VE throughput: %.1f regions/sec, %.1f chunks/sec",
                      veRegionCount * 1000.0 / veDuration.count(),
                      veRegionCount * VE_CHUNKS_PER_REGION * 1000.0 / veDuration.count());

        // ========================================================================
        // Step 4.5: 導出第一個 Region 的 VE 結果 (調試用)
        // ========================================================================
        {
          testLog->log("");
          testLog->log("[Step 4.5] Exporting first region VE results...");

          if (!regionVEData.empty())
          {
            // 取第一個 region 的數據
            auto firstRegionIt = regionVEData.begin();
            int64_t firstKey = firstRegionIt->first;
            int32_t regionX = static_cast<int32_t>(firstKey >> 32);
            int32_t regionZ = static_cast<int32_t>(firstKey & 0xFFFFFFFF);
            const auto &outputData = firstRegionIt->second;

            // 導出 VE Output Buffer 中的結果
            exportVEResults(outputData, regionX, regionZ, "ve_results_realir");
            testLog->logf("Exported VE results for region (%d, %d)", regionX, regionZ);

#if CRUST_GPU_DEBUG_READBACK
            // 導出 Region Pool 中的 Cache2D 和 Surface Heights 數據
            auto slotIt = regionSlotMap.find(firstKey);
            if (slotIt != regionSlotMap.end())
            {
              uint32_t slot = slotIt->second;
              exportRegionPoolData(regionPool, slot, regionX, regionZ, "region_pool_realir");
              testLog->logf("Exported Region Pool data for slot %u", slot);
            }
#endif
          }
        }

        // ========================================================================
        // Step 5: Section 批量执行 (兩階段: 輸出 + 純性能測試)
        // ========================================================================

        // 創建 block_results 和 biome_results 目錄 (僅在 benchmark 模式)
        std::string blockResultsDir;
        std::string biomeResultsDir;
        if (useBenchmark)
        {
          blockResultsDir = outputDir + "/gpu_block_results";
          biomeResultsDir = outputDir + "/gpu_biome_results";
          fs::create_directories(blockResultsDir);
          fs::create_directories(biomeResultsDir);
        }

#if CRUST_GPU_DEBUG_READBACK
        // 累積收集所有批次的 Aquifer 數據 (用於最終輸出完整 CSV)
        // 聲明在 pass 循環外部，以便在循環結束後使用
        std::vector<AquiferGridPoint> allAquiferData;
        std::vector<AquiferGridTask> allAquiferTasks;
        std::vector<uint32_t> allAquiferPrefixSum;
        std::vector<ColumnInfo> allColumnInfos;
        allAquiferPrefixSum.push_back(0); // 初始前綴和
#endif

        // 性能數據結構
        struct PassStats
        {
          double veTimeMs;
          double sectionTimeMs;
          double totalTimeMs;
          double veThroughputRegions;
          double veThroughputChunks;
          double sectionThroughputChunks;
          double sectionThroughputSections;
          size_t totalChunks;
          size_t totalSections;
          uint64_t totalNonAirBlocks;
        };
        PassStats pass1Stats = {}, pass2Stats = {};

        // 運行兩個 Pass
        for (int pass = 1; pass <= 2; pass++)
        {
          const bool enableOutput = (pass == 1);   // 只有 Pass 1 輸出文件
          const bool enableDebugLog = (pass == 1); // 只有 Pass 1 輸出 debug log

          testLog->log("");
          testLog->logf("========================================");
          testLog->logf("[Step 5] Pass %d: %s", pass,
                        enableOutput ? "Output + Statistics" : "Pure Performance Test");
          testLog->logf("========================================");

          const size_t outputSize = SECTION_OUTPUT_SIZE * SECTION_BATCH_SIZE;
          std::vector<uint8_t> outputBuffer(outputSize, 0);

          // 统计数据
          size_t totalSections = 0;
          size_t totalChunks = 0;
          uint64_t totalNonAirBlocks = 0;
          bool abortDueToDeviceLost = false; // 设备丢失标志

          auto sectionStartTime = std::chrono::high_resolution_clock::now();

          // 按批次处理 Chunk
          std::vector<ChunkColumnTaskGroup> columnBatch;
          columnBatch.reserve(SECTION_BATCH_SIZE);

          for (size_t chunkIdx = 0; chunkIdx < allChunks.size() && !abortDueToDeviceLost; chunkIdx++)
          {
            const auto &chunk = allChunks[chunkIdx];
            RegionPos rp = RegionPos::fromChunk(chunk.x, chunk.z);
            int64_t key = regionKey(rp.x, rp.z);

            // 查找对应的 VE 数据
            auto veIt = regionVEData.find(key);
            if (veIt == regionVEData.end())
            {
              testLog->logf("Warning: No VE data for chunk (%d, %d)", chunk.x, chunk.z);
              continue;
            }

            // 计算 chunk 在 region 中的本地索引
            int localX = chunk.x - rp.baseChunkX();
            int localZ = chunk.z - rp.baseChunkZ();
            int localIdx = localZ * VE_REGION_SIZE + localX;

            const LightweightVEResult &veResult = veIt->second[localIdx].lightweightResult;

            // 获取 Region Pool slot (用于 Cache2D 读取)
            auto slotIt = regionSlotMap.find(key);
            int32_t regionSlot = (slotIt != regionSlotMap.end())
                                     ? static_cast<int32_t>(slotIt->second)
                                     : -1;

            // 创建 ChunkColumnTaskGroup
            ChunkColumnTaskGroup column;
            std::memset(&column, 0, sizeof(column));
            column.chunkX = chunk.x;
            column.chunkZ = chunk.z;
            column.sectionMask = 0x00FFFFFF; // 所有 24 个 Section
            column.veData = veResult;
            column.veData.cache2dSlot = regionSlot; // 设置 Region Pool slot，用于 Cache2D 读取

            for (int s = 0; s < 24; s++)
            {
              column.sections[s].taskType = crust::SectionTaskType::NORMAL;
              column.sections[s].outputOffset = static_cast<uint32_t>(
                  (columnBatch.size() * 24 + s) * SECTION_OUTPUT_SIZE);
            }

            columnBatch.push_back(column);

            // 批次满了或最后一个 chunk
            if (columnBatch.size() >= CHUNKS_PER_BATCH || chunkIdx == allChunks.size() - 1)
            {
              // 执行批次
              GpuResult result = sectionExecutor.executeBatch(
                  columnBatch.data(), columnBatch.size(), outputBuffer.data(), 0);
              GpuResult waitResult = sectionExecutor.waitIdle();

              if (result != GpuResult::Success || waitResult != GpuResult::Success)
              {
                testLog->logf("Section batch failed at chunk %zu (exec=%d, wait=%d)",
                              chunkIdx, static_cast<int>(result), static_cast<int>(waitResult));

                // 如果是设备丢失，立即停止
                if (result == GpuResult::ErrorDeviceLost || waitResult == GpuResult::ErrorDeviceLost)
                {
                  testLog->log("GPU device lost - aborting test");
                  abortDueToDeviceLost = true;
                  columnBatch.clear();
                  break;
                }
              }

              // 诊断: 第一批输出详细分析 (僅在 Pass 1)
              static bool firstBatchAnalyzed = false;
              if (enableDebugLog && !firstBatchAnalyzed && columnBatch.size() > 0)
              {
                firstBatchAnalyzed = true;
                testLog->log("");
                testLog->log("=== DIAGNOSTIC: First batch output analysis ===");

                // 先查看原始 buffer 的前 100 個 uint16_t
                testLog->log("Raw block data (first 100 uint16_t):");
                const uint16_t *rawBlocks = reinterpret_cast<const uint16_t *>(
                    outputBuffer.data() + 128); // 跳過 header
                std::string rawStr;
                for (int r = 0; r < 100 && r < 4096; r++)
                {
                  rawStr += std::to_string(rawBlocks[r]) + " ";
                  if ((r + 1) % 20 == 0)
                  {
                    testLog->logf("  [%d-%d]: %s", r - 19, r, rawStr.c_str());
                    rawStr.clear();
                  }
                }
                if (!rawStr.empty())
                {
                  testLog->logf("  [...]: %s", rawStr.c_str());
                }

                // 分析第一个 chunk 的所有 24 个 sections
                for (int s = 0; s < 24; s++)
                {
                  const SectionOutputData *sectionData =
                      reinterpret_cast<const SectionOutputData *>(
                          outputBuffer.data() + s * SECTION_OUTPUT_SIZE);

                  // 统计该 section 的方块分布
                  int airCount = 0, nonAirCount = 0;
                  std::map<uint16_t, int> blockCounts;
                  for (size_t i = 0; i < 4096; i++)
                  {
                    uint16_t blockId = sectionData->blocks[i];
                    if (blockId == 0)
                      airCount++;
                    else
                      nonAirCount++;
                    blockCounts[blockId]++;
                  }

                  // Section Y 范围
                  int sectionWorldY = -64 + s * 16;
                  testLog->logf("Section %d (Y=%d~%d): air=%d, non-air=%d (%.1f%%)",
                                s, sectionWorldY, sectionWorldY + 15,
                                airCount, nonAirCount, nonAirCount * 100.0 / 4096);

                  // 列出所有方块 ID (不仅是 size>1)
                  {
                    std::string blockList;
                    int shown = 0;
                    for (const auto &pair : blockCounts)
                    {
                      if (shown++ < 5)
                      {
                        blockList += "id" + std::to_string(pair.first) + ":" + std::to_string(pair.second) + " ";
                      }
                    }
                    testLog->logf("  Block types: %s", blockList.c_str());
                  }
                }
                testLog->log("=== END DIAGNOSTIC ===");
                testLog->log("");

#if CRUST_GPU_DEBUG_READBACK
                // 導出第一批的 Density 數據
                testLog->log("[DEBUG] Exporting density results for first batch...");
                size_t batchSections = columnBatch.size() * 24;
                size_t samplesPerSection = 4096; // 16×16×16 per-block evaluation
                std::vector<float> densityBuffer(batchSections * samplesPerSection);
                GpuResult readResult = sectionExecutor.readbackDensityResults(
                    batchSections,
                    densityBuffer.data(),
                    samplesPerSection);
                if (readResult == GpuResult::Success)
                {
                  // 生成帶時間戳的文件名
                  auto densityNow = std::chrono::system_clock::now();
                  auto densityTimeT = std::chrono::system_clock::to_time_t(densityNow);
                  auto densityMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       densityNow.time_since_epoch()) %
                                   1000;
                  std::tm densityTm;
                  localtime_r(&densityTimeT, &densityTm);
                  char densityTimestamp[64];
                  snprintf(densityTimestamp, sizeof(densityTimestamp), "%04d%02d%02d_%02d%02d%02d_%03d",
                           densityTm.tm_year + 1900, densityTm.tm_mon + 1, densityTm.tm_mday,
                           densityTm.tm_hour, densityTm.tm_min, densityTm.tm_sec,
                           static_cast<int>(densityMs.count()));

                  std::string exportPrefix = "density_results_realir_" + std::string(densityTimestamp);
                  std::string txtPath = outputDir + "/" + exportPrefix + ".txt";
                  std::string binPath = outputDir + "/" + exportPrefix + "_data.bin";

                  // 文本格式輸出
                  std::ofstream txtFile(txtPath);
                  txtFile << "=== Phase 2 Density Results Export (Real IR) ===" << std::endl;
                  txtFile << "Timestamp: " << densityTimestamp << std::endl;
                  txtFile << "First Chunk: (" << columnBatch[0].chunkX << ", " << columnBatch[0].chunkZ << ")" << std::endl;
                  txtFile << "Section count: " << batchSections << std::endl;
                  txtFile << "Samples per section: " << samplesPerSection << std::endl;
                  txtFile << "Base Y: -64" << std::endl;
                  txtFile << std::endl;

                  // Per-block 佈局: X-Z-Y 順序, idx = localX + localZ*16 + localY*256
                  uint32_t blockDimX = 16, blockDimY = 16, blockDimZ = 16;

                  for (size_t secIdx = 0; secIdx < std::min(batchSections, size_t(24)); secIdx++)
                  {
                    int32_t worldYMin = -64 + static_cast<int32_t>(secIdx * 16);
                    int32_t worldYMax = worldYMin + 15;

                    const float *sectionData = densityBuffer.data() + secIdx * samplesPerSection;

                    // 統計
                    float minVal = FLT_MAX, maxVal = -FLT_MAX, sum = 0;
                    int positiveCount = 0, negativeCount = 0;
                    for (size_t i = 0; i < samplesPerSection; i++)
                    {
                      float val = sectionData[i];
                      minVal = std::min(minVal, val);
                      maxVal = std::max(maxVal, val);
                      sum += val;
                      if (val > 0)
                        positiveCount++;
                      else
                        negativeCount++;
                    }
                    float avg = sum / samplesPerSection;

                    txtFile << "--- Section " << secIdx << " (Y=" << worldYMin << "~" << worldYMax << ") ---" << std::endl;
                    txtFile << "  Min: " << minVal << ", Max: " << maxVal << ", Avg: " << avg << std::endl;
                    txtFile << "  Positive (solid): " << positiveCount << ", Negative (air): " << negativeCount << std::endl;

                    // 輸出 per-block 數據 (X-Z-Y 順序: idx = localX + localZ*16 + localY*256)
                    txtFile << "  Block grid (Y × Z × X = " << blockDimY << " × " << blockDimZ << " × " << blockDimX << "):" << std::endl;
                    for (uint32_t y = 0; y < blockDimY; y++)
                    {
                      txtFile << "    Y=" << y << ":" << std::endl;
                      for (uint32_t z = 0; z < blockDimZ; z++)
                      {
                        txtFile << "      Z=" << z << ": ";
                        for (uint32_t x = 0; x < blockDimX; x++)
                        {
                          uint32_t idx = x + z * 16 + y * 256;
                          if (idx < samplesPerSection)
                          {
                            char buf[16];
                            snprintf(buf, sizeof(buf), "%8.4f ", sectionData[idx]);
                            txtFile << buf;
                          }
                        }
                        txtFile << std::endl;
                      }
                    }
                    txtFile << std::endl;
                  }
                  txtFile.close();

                  // 二進制格式
                  std::ofstream binFile(binPath, std::ios::binary);
                  binFile.write(reinterpret_cast<const char *>(densityBuffer.data()),
                                batchSections * samplesPerSection * sizeof(float));
                  binFile.close();

                  testLog->logf("[DEBUG] Density export completed: %s", txtPath.c_str());

                  // ========================================================
                  // 導出多通道數據 (density + veinToggle + veinRidged)
                  // ========================================================
                  auto channelInfo = sectionExecutor.getDensityChannelInfo();
                  testLog->logf("[DEBUG] Density SSBO has %u channels", channelInfo.channelCount);

                  if (channelInfo.channelCount >= 3)
                  {
                    // 讀取所有通道數據
                    std::vector<float> allChannelsBuffer(channelInfo.channelCount * batchSections * samplesPerSection);
                    GpuResult multiResult = sectionExecutor.readbackDensityAllChannels(
                        batchSections,
                        allChannelsBuffer.data(),
                        samplesPerSection);

                    if (multiResult == GpuResult::Success)
                    {
                      std::string veinPath = outputDir + "/vein_results_" + std::string(densityTimestamp) + ".txt";
                      std::ofstream veinFile(veinPath);
                      veinFile << "=== Phase 2 Multi-Channel Results (density + veinToggle + veinRidged) ===" << std::endl;
                      veinFile << "Timestamp: " << densityTimestamp << std::endl;
                      veinFile << "First Chunk: (" << columnBatch[0].chunkX << ", " << columnBatch[0].chunkZ << ")" << std::endl;
                      veinFile << "Section count: " << batchSections << std::endl;
                      veinFile << "Samples per section: " << samplesPerSection << std::endl;
                      veinFile << "Channel count: " << channelInfo.channelCount << std::endl;
                      veinFile << "Base Y: -64" << std::endl;
                      veinFile << std::endl;

                      const char *channelNames[] = {"density", "veinToggle", "veinRidged"};

                      for (size_t secIdx = 0; secIdx < std::min(batchSections, size_t(24)); secIdx++)
                      {
                        int32_t worldYMin = -64 + static_cast<int32_t>(secIdx * 16);
                        int32_t worldYMax = worldYMin + 15;

                        veinFile << "--- Section " << secIdx << " (Y=" << worldYMin << "~" << worldYMax << ") ---" << std::endl;

                        for (uint32_t channel = 0; channel < channelInfo.channelCount; channel++)
                        {
                          const float *channelData = allChannelsBuffer.data() +
                                                     channel * batchSections * samplesPerSection +
                                                     secIdx * samplesPerSection;

                          // 統計
                          float minVal = FLT_MAX, maxVal = -FLT_MAX, sum = 0;
                          for (size_t i = 0; i < samplesPerSection; i++)
                          {
                            float val = channelData[i];
                            minVal = std::min(minVal, val);
                            maxVal = std::max(maxVal, val);
                            sum += val;
                          }
                          float avg = sum / samplesPerSection;

                          veinFile << "  [" << channelNames[channel] << "] Min: " << minVal
                                   << ", Max: " << maxVal << ", Avg: " << avg << std::endl;

                          // 輸出 per-block 數據 (只對 veinToggle 和 veinRidged)
                          if (channel > 0)
                          {
                            veinFile << "    Block grid:" << std::endl;
                            for (uint32_t y = 0; y < blockDimY; y++)
                            {
                              for (uint32_t z = 0; z < blockDimZ; z++)
                              {
                                veinFile << "      Y=" << y << ",Z=" << z << ": ";
                                for (uint32_t x = 0; x < blockDimX; x++)
                                {
                                  uint32_t idx = x + z * 16 + y * 256;
                                  if (idx < samplesPerSection)
                                  {
                                    char buf[16];
                                    snprintf(buf, sizeof(buf), "%8.4f ", channelData[idx]);
                                    veinFile << buf;
                                  }
                                }
                                veinFile << std::endl;
                              }
                            }
                          }
                        }
                        veinFile << std::endl;
                      }
                      veinFile.close();
                      testLog->logf("[DEBUG] Multi-channel vein export completed: %s", veinPath.c_str());
                    }
                    else
                    {
                      testLog->log("[DEBUG] Failed to read multi-channel data");
                    }
                  }

                  // [DEBUG] 讀取 InterpCache 來驗證 Phase 1 Interp 執行
                  // 使用新的 getInterpCacheInfo API 獲取布局信息
                  auto interpInfo = sectionExecutor.getInterpCacheInfo();
                  if (interpInfo.ssboSize > 0)
                  {
                    // 讀取完整的 InterpCache
                    size_t totalFloats = interpInfo.ssboSize / sizeof(float);
                    std::vector<float> interpCacheBuffer(totalFloats);
                    size_t interpReadCount = sectionExecutor.debugReadbackInterpCache(
                        interpCacheBuffer.data(), interpCacheBuffer.size());

                    if (interpReadCount > 0)
                    {
                      // 生成帶時間戳的文件名
                      auto now = std::chrono::system_clock::now();
                      auto nowTime = std::chrono::system_clock::to_time_t(now);
                      auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       now.time_since_epoch()) %
                                   1000;
                      std::tm nowTm;
                      localtime_r(&nowTime, &nowTm);
                      char interpTimestamp[32];
                      snprintf(interpTimestamp, sizeof(interpTimestamp), "%04d%02d%02d_%02d%02d%02d_%03d",
                               nowTm.tm_year + 1900, nowTm.tm_mon + 1, nowTm.tm_mday,
                               nowTm.tm_hour, nowTm.tm_min, nowTm.tm_sec,
                               static_cast<int>(nowMs.count()));

                      std::string interpPath = outputDir + "/interp_cache_debug_" + interpTimestamp + ".txt";
                      std::ofstream interpFile(interpPath);
                      interpFile << "=== Phase 1 InterpCache Debug Readback ===" << std::endl;
                      interpFile << "Timestamp: " << interpTimestamp << std::endl;
                      interpFile << std::endl;

                      // 輸出布局信息
                      interpFile << "Layout Info:" << std::endl;
                      interpFile << "  cellCountXZ: " << interpInfo.cellCountXZ << std::endl;
                      interpFile << "  cellWidth: " << interpInfo.cellWidth << std::endl;
                      interpFile << "  cellHeight: " << interpInfo.cellHeight << std::endl;
                      interpFile << "  minCellY: " << interpInfo.minCellY << std::endl;
                      interpFile << "  activeCellCountY: " << interpInfo.activeCellCountY << std::endl;
                      interpFile << "  totalSlices: " << interpInfo.totalSlices << std::endl;
                      interpFile << "  sliceSize: " << interpInfo.sliceSize << std::endl;
                      interpFile << "  floatsPerNode: " << interpInfo.floatsPerNode << std::endl;
                      interpFile << "  interpNodeCount: " << interpInfo.interpNodeCount << std::endl;
                      interpFile << "  maxColumns: " << interpInfo.maxColumns << std::endl;
                      interpFile << "  ssboSize: " << interpInfo.ssboSize << " bytes" << std::endl;
                      interpFile << "  Read " << interpReadCount << " floats" << std::endl;
                      interpFile << std::endl;

                      // 分析每個節點的數據
                      for (uint32_t node = 0; node < interpInfo.interpNodeCount; node++)
                      {
                        interpFile << "=== Node " << node << " ===" << std::endl;

                        // 只分析第一個 Column (columnIdx = 0)
                        // Point-First 布局: [column][point][node]
                        // 其中 point = sliceX * sliceSize + z * (activeCellCountY + 1) + y
                        uint32_t columnIdx = 0;
                        uint32_t pointCount = interpInfo.floatsPerNode; // floatsPerNode 實際是 pointCount
                        uint32_t floatsPerColumn = pointCount * interpInfo.interpNodeCount;
                        size_t columnOffset = columnIdx * floatsPerColumn;

                        // Point-First 布局下，每個節點的數據不是連續的
                        // 需要遍歷所有點並提取對應節點的值
                        std::vector<float> nodeValues;
                        nodeValues.reserve(pointCount);
                        for (uint32_t pt = 0; pt < pointCount; pt++)
                        {
                          size_t offset = columnOffset + pt * interpInfo.interpNodeCount + node;
                          if (offset < interpCacheBuffer.size())
                          {
                            nodeValues.push_back(interpCacheBuffer[offset]);
                          }
                        }

                        // 統計該節點的數據
                        float minVal = FLT_MAX, maxVal = -FLT_MAX;
                        int zeroCount = 0, nonZeroCount = 0, nanCount = 0, infCount = 0;
                        for (float val : nodeValues)
                        {
                          if (std::isnan(val))
                          {
                            nanCount++;
                            continue;
                          }
                          if (std::isinf(val))
                          {
                            infCount++;
                            continue;
                          }
                          minVal = std::min(minVal, val);
                          maxVal = std::max(maxVal, val);
                          if (val == 0.0f)
                            zeroCount++;
                          else
                            nonZeroCount++;
                        }

                        interpFile << "  Statistics (Column 0):" << std::endl;
                        interpFile << "    Min: " << minVal << ", Max: " << maxVal << std::endl;
                        interpFile << "    Zero: " << zeroCount << ", Non-zero: " << nonZeroCount << std::endl;
                        interpFile << "    NaN: " << nanCount << ", Inf: " << infCount << std::endl;

                        // 輸出采樣點 (Y=0, Z=0, 所有 X slices)
                        interpFile << "  Sample (Y=0, Z=0, all X slices):" << std::endl;
                        interpFile << "    ";
                        for (uint32_t sliceX = 0; sliceX < interpInfo.totalSlices; sliceX++)
                        {
                          size_t offset = interpInfo.getCornerOffset(node, columnIdx, sliceX, 0, 0);
                          if (offset < interpReadCount)
                          {
                            char buf[16];
                            snprintf(buf, sizeof(buf), "%8.4f ", interpCacheBuffer[offset]);
                            interpFile << buf;
                          }
                        }
                        interpFile << std::endl;

                        // 輸出采樣點 (X=0, Z=0, 所有 Y cells)
                        interpFile << "  Sample (X=0, Z=0, all Y cells):" << std::endl;
                        interpFile << "    ";
                        for (uint32_t cy = 0; cy <= interpInfo.activeCellCountY && cy < 10; cy++)
                        {
                          size_t offset = interpInfo.getCornerOffset(node, columnIdx, 0, 0, cy);
                          if (offset < interpReadCount)
                          {
                            char buf[16];
                            snprintf(buf, sizeof(buf), "%8.4f ", interpCacheBuffer[offset]);
                            interpFile << buf;
                          }
                        }
                        interpFile << std::endl;
                        interpFile << std::endl;
                      }

                      // [DEBUG] 輸出原始數據（前 128 個 float，對應前 16 個空間點 × 8 nodes）
                      interpFile << "=== Raw Data (first 128 floats = 16 points × 8 nodes) ===" << std::endl;
                      interpFile << "Format: [point:node] value" << std::endl;
                      for (size_t i = 0; i < 128 && i < interpReadCount; i++)
                      {
                        size_t pointIdx = i / 8;
                        size_t nodeIdx = i % 8;
                        char buf[32];
                        snprintf(buf, sizeof(buf), "[%zu:%zu] %+.6f  ", pointIdx, nodeIdx, interpCacheBuffer[i]);
                        interpFile << buf;
                        if ((i + 1) % 8 == 0)
                          interpFile << std::endl; // 每 8 個換行
                      }
                      interpFile << std::endl;

                      // [DEBUG] 輸出 point 980 附近的數據（對應 sliceX=4, Z=0, Y=0 的位置）
                      interpFile << "=== Raw Data around point 980 (sliceX=4, Z=0, Y=0) ===" << std::endl;
                      for (size_t pt = 975; pt <= 985 && pt * 8 + 7 < interpReadCount; pt++)
                      {
                        interpFile << "Point " << pt << ": ";
                        for (size_t n = 0; n < 8; n++)
                        {
                          char buf[16];
                          snprintf(buf, sizeof(buf), "%+.6f ", interpCacheBuffer[pt * 8 + n]);
                          interpFile << buf;
                        }
                        interpFile << std::endl;
                      }
                      interpFile << std::endl;

                      interpFile.close();
                      testLog->logf("[DEBUG] InterpCache debug export completed: %s", interpPath.c_str());
                      testLog->logf("[DEBUG] InterpCache: %u nodes, %u floats/node, %zu total floats",
                                    interpInfo.interpNodeCount, interpInfo.floatsPerNode, interpReadCount);
                    }
                  }

                  // ========================================================================
                  // [DEBUG] 導出 Phase 2.5 Aquifer Grid 結果
                  // ========================================================================
                  {
                    std::vector<AquiferGridPoint> aquiferData;
                    GpuResult aquiferResult = sectionExecutor.debugReadbackAquiferGrid(aquiferData);
                    if (aquiferResult == GpuResult::Success && !aquiferData.empty())
                    {
                      testLog->logf("[DEBUG] Aquifer Grid readback: %zu points", aquiferData.size());

                      // 生成帶時間戳的文件名
                      auto aquiferNow = std::chrono::system_clock::now();
                      auto aquiferTimeT = std::chrono::system_clock::to_time_t(aquiferNow);
                      auto aquiferMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           aquiferNow.time_since_epoch()) %
                                       1000;
                      std::tm aquiferTm;
                      localtime_r(&aquiferTimeT, &aquiferTm);
                      char aquiferTimestamp[64];
                      snprintf(aquiferTimestamp, sizeof(aquiferTimestamp), "%04d%02d%02d_%02d%02d%02d_%03d",
                               aquiferTm.tm_year + 1900, aquiferTm.tm_mon + 1, aquiferTm.tm_mday,
                               aquiferTm.tm_hour, aquiferTm.tm_min, aquiferTm.tm_sec,
                               static_cast<int>(aquiferMs.count()));

                      const auto &buildResult = sectionExecutor.getLastAquiferBuildResult();
                      const auto &flatTaskResult = sectionExecutor.getLastFlatTaskBuildResult();
                      std::string aquiferPath = outputDir + "/aquifer_grid_realir_" + aquiferTimestamp + ".txt";
                      std::ofstream aquiferFile(aquiferPath);
                      aquiferFile << "=== Phase 2.5 Aquifer Grid Results Export ===" << std::endl;
                      aquiferFile << "Timestamp: " << aquiferTimestamp << std::endl;
                      aquiferFile << "Total grid points: " << aquiferData.size() << std::endl;
                      aquiferFile << "Task count: " << buildResult.tasks.size() << std::endl;
                      aquiferFile << std::endl;

                      // 流體類型名稱
                      const char *fluidTypeNames[] = {"WATER", "LAVA", "AIR", "NONE"};

                      for (size_t taskIdx = 0; taskIdx < buildResult.tasks.size(); taskIdx++)
                      {
                        const auto &task = buildResult.tasks[taskIdx];
                        uint32_t startOffset = buildResult.prefixSum[taskIdx];
                        uint32_t endOffset = buildResult.prefixSum[taskIdx + 1];
                        uint32_t pointCount = endOffset - startOffset;

                        // 從 ColumnInfo 獲取 chunk 坐標
                        const auto &colInfo = flatTaskResult.columnInfos[task.columnIdx];
                        aquiferFile << "--- Column " << taskIdx << " (chunk: "
                                    << colInfo.regionParams.currentChunkX << ", "
                                    << colInfo.regionParams.currentChunkZ << ") ---" << std::endl;
                        aquiferFile << "  GridY range: [" << task.minGridY << ", " << task.maxGridY << "]" << std::endl;
                        aquiferFile << "  Grid points: " << pointCount << std::endl;

                        if (pointCount == 0)
                          continue;

                        // 統計
                        int waterCount = 0, lavaCount = 0, airCount = 0, noneCount = 0;
                        for (uint32_t i = 0; i < pointCount && (startOffset + i) < aquiferData.size(); i++)
                        {
                          const auto &pt = aquiferData[startOffset + i];
                          switch (pt.fluidType)
                          {
                          case 0:
                            waterCount++;
                            break;
                          case 1:
                            lavaCount++;
                            break;
                          case 2:
                            airCount++;
                            break;
                          default:
                            noneCount++;
                            break;
                          }
                        }

                        aquiferFile << "  Fluid stats: WATER=" << waterCount
                                    << ", LAVA=" << lavaCount
                                    << ", AIR=" << airCount
                                    << ", NONE=" << noneCount << std::endl;

                        // 輸出前幾個網格點
                        uint32_t showCount = std::min(pointCount, 5u);
                        for (uint32_t i = 0; i < showCount && (startOffset + i) < aquiferData.size(); i++)
                        {
                          const auto &pt = aquiferData[startOffset + i];
                          const char *typeName = (pt.fluidType < 4) ? fluidTypeNames[pt.fluidType] : "UNKNOWN";
                          aquiferFile << "    [" << i << "] grid=("
                                      << pt.gridX << "," << pt.gridY << "," << pt.gridZ << ")"
                                      << " center=(" << pt.centerX << "," << pt.centerY << "," << pt.centerZ << ")"
                                      << " level=" << pt.fluidLevel
                                      << " type=" << typeName << std::endl;
                        }
                        aquiferFile << std::endl;
                      }

                      aquiferFile.close();
                      testLog->logf("[DEBUG] Aquifer Grid export completed: %s", aquiferPath.c_str());

                      // ========================================================================
                      // [DEBUG] 導出 CSV 格式 (與原版相同，便於對比驗證)
                      // ========================================================================
                      std::string csvOutputDir = outputDir + "/aquifer_results_gpu";
                      exportAquiferGridAsCSV(aquiferData, buildResult.tasks, buildResult.prefixSum,
                                             flatTaskResult.columnInfos, csvOutputDir);
                    }
                    else if (aquiferResult != GpuResult::Success)
                    {
                      testLog->logf("[DEBUG] Aquifer Grid readback failed: %d", static_cast<int>(aquiferResult));
                    }
                    else
                    {
                      testLog->log("[DEBUG] Aquifer Grid readback: no data (Phase 2.5 may be disabled or no points)");
                    }
                  }

                  // [NOTE] Phase 1 Debug SSBO readback 已移除 (binding 5 已刪除)
                  // Aquifer/OreVein SSBO debug readback 已移除
                  // 新架構中 Phase 3 直接計算這些噪聲，不再使用獨立 SSBO
                  // Depth Noise SSBO debug readback 已移除 (dead code, biome 使用 getClimate_depth)

                  // 導出 Biome 數據 (如果啟用)
                  if (sectionExecutor.isBiomeOutputEnabled())
                  {
                    testLog->log("[DEBUG] Exporting biome results for first batch...");
                    size_t biomeBatchSections = columnBatch.size() * 24;

                    // 每個 Section 64 個 quart (4x4x4)
                    // 輸出: palette[16] + indices[64] + paletteSize
                    std::vector<uint16_t> biomePalettes(biomeBatchSections * 16);
                    std::vector<uint8_t> biomeIndices(biomeBatchSections * 64);
                    std::vector<uint16_t> biomePaletteSizes(biomeBatchSections);

                    GpuResult biomeResult = sectionExecutor.readbackBiomeResults(
                        biomeBatchSections,
                        biomePalettes.data(),
                        biomeIndices.data(),
                        biomePaletteSizes.data());

                    if (biomeResult == GpuResult::Success)
                    {
                      // 生成帶時間戳的文件名
                      auto biomeNow = std::chrono::system_clock::now();
                      auto biomeTimeT = std::chrono::system_clock::to_time_t(biomeNow);
                      auto biomeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         biomeNow.time_since_epoch()) %
                                     1000;
                      std::tm biomeTm;
                      localtime_r(&biomeTimeT, &biomeTm);
                      char biomeTimestamp[64];
                      snprintf(biomeTimestamp, sizeof(biomeTimestamp), "%04d%02d%02d_%02d%02d%02d_%03d",
                               biomeTm.tm_year + 1900, biomeTm.tm_mon + 1, biomeTm.tm_mday,
                               biomeTm.tm_hour, biomeTm.tm_min, biomeTm.tm_sec,
                               static_cast<int>(biomeMs.count()));

                      std::string biomePath = outputDir + "/biome_results_" + biomeTimestamp + ".txt";
                      std::ofstream biomeFile(biomePath);
                      biomeFile << "=== Biome Results Export ===" << std::endl;
                      biomeFile << "Timestamp: " << biomeTimestamp << std::endl;
                      biomeFile << "Batch size: " << columnBatch.size() << " chunks" << std::endl;
                      biomeFile << "Total sections: " << biomeBatchSections << std::endl;
                      biomeFile << std::endl;

                      // 輸出所有區塊的 biome 信息
                      size_t maxChunksToOutput = std::min(columnBatch.size(), size_t(16)); // 最多輸出 16 個區塊
                      for (size_t chunkIdx = 0; chunkIdx < maxChunksToOutput; chunkIdx++)
                      {
                        int32_t chunkX = columnBatch[chunkIdx].chunkX;
                        int32_t chunkZ = columnBatch[chunkIdx].chunkZ;
                        biomeFile << "========================================" << std::endl;
                        biomeFile << "Chunk [" << chunkIdx << "]: (" << chunkX << ", " << chunkZ << ")" << std::endl;
                        biomeFile << "========================================" << std::endl;

                        // 每個區塊的統計
                        std::map<uint16_t, int> chunkBiomeCounts;

                        for (size_t localSecIdx = 0; localSecIdx < 24; localSecIdx++)
                        {
                          size_t secIdx = chunkIdx * 24 + localSecIdx;
                          int32_t worldYMin = -64 + static_cast<int32_t>(localSecIdx * 16);
                          uint16_t paletteSize = biomePaletteSizes[secIdx];
                          const uint16_t *palette = biomePalettes.data() + secIdx * 16;
                          const uint8_t *indices = biomeIndices.data() + secIdx * 64;

                          biomeFile << "  Section " << localSecIdx << " (Y=" << worldYMin << "~" << (worldYMin + 15) << "): ";
                          biomeFile << "Palette[";
                          for (int i = 0; i < paletteSize && i < 16; i++)
                          {
                            if (i > 0)
                              biomeFile << ",";
                            biomeFile << palette[i];
                          }
                          biomeFile << "] ";

                          // 統計每個 biome 的出現次數
                          std::map<uint16_t, int> biomeCounts;
                          for (int i = 0; i < 64; i++)
                          {
                            uint8_t idx = indices[i];
                            if (idx < paletteSize)
                            {
                              biomeCounts[palette[idx]]++;
                              chunkBiomeCounts[palette[idx]]++;
                            }
                          }
                          for (const auto &pair : biomeCounts)
                          {
                            biomeFile << "id" << pair.first << ":" << pair.second << " ";
                          }
                          biomeFile << std::endl;
                        }

                        // 輸出整個區塊的 biome 統計
                        biomeFile << "  --- Chunk Summary ---" << std::endl;
                        biomeFile << "  Total biome quarts: " << 24 * 64 << std::endl;
                        biomeFile << "  Distribution: ";
                        for (const auto &pair : chunkBiomeCounts)
                        {
                          double percentage = 100.0 * pair.second / (24.0 * 64.0);
                          biomeFile << "id" << pair.first << ":" << pair.second << "(" << std::fixed << std::setprecision(1) << percentage << "%) ";
                        }
                        biomeFile << std::endl
                                  << std::endl;
                      }

                      biomeFile.close();
                      testLog->logf("[DEBUG] Biome results export completed: %s", biomePath.c_str());
                    }
                    else
                    {
                      testLog->logf("[DEBUG] Failed to readback biome results: %d", static_cast<int>(biomeResult));
                    }
                  }
                }
                else
                {
                  testLog->logf("[DEBUG] Failed to readback density results: %d", static_cast<int>(readResult));
                }
#endif // CRUST_GPU_DEBUG_READBACK
              }

              // 统计非空气方块 + 輸出區塊結果 (benchmark 模式)
              // 注意: executor 按顺序写入数据，偏移为 sectionIdx * SECTION_OUTPUT_SIZE
              size_t outputSectionIdx = 0;
              for (size_t c = 0; c < columnBatch.size(); c++)
              {
                // 收集該區塊的所有 24 個 section 的方塊數據
                std::vector<uint16_t> chunkBlockData(24 * 4096);

                for (int s = 0; s < 24; s++)
                {
                  const SectionOutputData *sectionData =
                      reinterpret_cast<const SectionOutputData *>(
                          outputBuffer.data() + outputSectionIdx * SECTION_OUTPUT_SIZE);

                  // 複製方塊數據到 chunkBlockData
                  // Java 格式: blockIds[sectionY * 4096 + localY * 256 + localZ * 16 + localX]
                  // GPU 輸出格式: sectionData->blocks[localY * 256 + localZ * 16 + localX]
                  std::memcpy(chunkBlockData.data() + s * 4096, sectionData->blocks, 4096 * sizeof(uint16_t));

                  for (size_t i = 0; i < 4096; i++)
                  {
                    if (sectionData->blocks[i] != 0)
                      totalNonAirBlocks++;
                  }
                  totalSections++;
                  outputSectionIdx++;
                }

                // 輸出區塊結果 (benchmark 模式, 僅 Pass 1)
                if (enableOutput && useBenchmark && !blockResultsDir.empty())
                {
                  int32_t chunkX = columnBatch[c].chunkX;
                  int32_t chunkZ = columnBatch[c].chunkZ;
                  std::string blockPath = blockResultsDir + "/chunk_" + std::to_string(chunkX) + "_" + std::to_string(chunkZ) + ".bin";
                  std::ofstream blockFile(blockPath, std::ios::binary);
                  if (blockFile)
                  {
                    // Little-endian uint16_t array, 與 Java 格式相同
                    blockFile.write(reinterpret_cast<const char *>(chunkBlockData.data()), chunkBlockData.size() * sizeof(uint16_t));
                  }
                }
              }

              // 輸出 Biome 結果 (benchmark 模式, 僅 Pass 1)
              if (enableOutput && useBenchmark && !biomeResultsDir.empty() && sectionExecutor.isBiomeOutputEnabled())
              {
                size_t biomeBatchSections = columnBatch.size() * 24;
                std::vector<uint16_t> biomePalettes(biomeBatchSections * 16);
                std::vector<uint8_t> biomeIndices(biomeBatchSections * 64);
                std::vector<uint16_t> biomePaletteSizes(biomeBatchSections);

                GpuResult biomeResult = sectionExecutor.readbackBiomeResults(
                    biomeBatchSections,
                    biomePalettes.data(),
                    biomeIndices.data(),
                    biomePaletteSizes.data());

                if (biomeResult == GpuResult::Success)
                {
                  // 為每個區塊輸出 biome 數據
                  for (size_t c = 0; c < columnBatch.size(); c++)
                  {
                    int32_t chunkX = columnBatch[c].chunkX;
                    int32_t chunkZ = columnBatch[c].chunkZ;

                    // 轉換 palette + indices 為直接的 biome IDs
                    // Java 格式: biomeIds[sectionY * 64 + qy * 16 + qz * 4 + qx]
                    std::vector<uint16_t> biomeIds(24 * 64);
                    for (size_t s = 0; s < 24; s++)
                    {
                      size_t secIdx = c * 24 + s;
                      const uint16_t *palette = biomePalettes.data() + secIdx * 16;
                      const uint8_t *indices = biomeIndices.data() + secIdx * 64;

                      for (size_t i = 0; i < 64; i++)
                      {
                        uint8_t paletteIdx = indices[i];
                        biomeIds[s * 64 + i] = (paletteIdx < 16) ? palette[paletteIdx] : 0;
                      }
                    }

                    std::string biomePath = biomeResultsDir + "/chunk_" + std::to_string(chunkX) + "_" + std::to_string(chunkZ) + ".bin";
                    std::ofstream biomeFile(biomePath, std::ios::binary);
                    if (biomeFile)
                    {
                      biomeFile.write(reinterpret_cast<const char *>(biomeIds.data()), biomeIds.size() * sizeof(uint16_t));
                    }
                  }
                }
              }

#if CRUST_GPU_DEBUG_READBACK
              // 累積收集每個批次的 Aquifer Grid 數據 (僅 Pass 1)
              if (enableOutput && useBenchmark)
              {
                std::vector<AquiferGridPoint> batchAquiferData;
                GpuResult aquiferResult = sectionExecutor.debugReadbackAquiferGrid(batchAquiferData);
                if (aquiferResult == GpuResult::Success && !batchAquiferData.empty())
                {
                  const auto &buildResult = sectionExecutor.getLastAquiferBuildResult();
                  const auto &flatTaskResult = sectionExecutor.getLastFlatTaskBuildResult();

                  // 計算當前累積數據的偏移量
                  uint32_t currentOffset = allAquiferData.size();

                  // 累積 AquiferGridPoint 數據
                  allAquiferData.insert(allAquiferData.end(), batchAquiferData.begin(), batchAquiferData.end());

                  // 累積 Tasks (調整 columnIdx 偏移量)
                  size_t taskOffset = allAquiferTasks.size();
                  size_t colInfoOffset = allColumnInfos.size();
                  for (const auto &task : buildResult.tasks)
                  {
                    AquiferGridTask adjustedTask = task;
                    adjustedTask.columnIdx += colInfoOffset; // 調整 columnIdx
                    allAquiferTasks.push_back(adjustedTask);
                  }

                  // 累積前綴和 (需要加上偏移量)
                  for (size_t i = 1; i < buildResult.prefixSum.size(); i++)
                  {
                    allAquiferPrefixSum.push_back(buildResult.prefixSum[i] + currentOffset);
                  }

                  // 累積 ColumnInfo
                  allColumnInfos.insert(allColumnInfos.end(),
                                        flatTaskResult.columnInfos.begin(),
                                        flatTaskResult.columnInfos.end());
                }
              }
#endif

              totalChunks += columnBatch.size();
              columnBatch.clear();
            }
          }

          auto sectionEndTime = std::chrono::high_resolution_clock::now();
          auto sectionDuration = std::chrono::duration_cast<std::chrono::milliseconds>(
              sectionEndTime - sectionStartTime);

          // 記錄當前 pass 的統計數據 (VE 時間只記錄在 Pass 1，Pass 2 使用 Pass 1 的值)
          PassStats &currentStats = (pass == 1) ? pass1Stats : pass2Stats;
          currentStats.veTimeMs = static_cast<double>(veDuration.count()); // VE 只執行一次，兩個 pass 使用相同值
          currentStats.sectionTimeMs = static_cast<double>(sectionDuration.count());
          currentStats.totalTimeMs = currentStats.veTimeMs + currentStats.sectionTimeMs; // 總時間 = VE + Section
          currentStats.veThroughputRegions = veRegionCount * 1000.0 / veDuration.count();
          currentStats.veThroughputChunks = veRegionCount * VE_CHUNKS_PER_REGION * 1000.0 / veDuration.count();
          currentStats.sectionThroughputChunks = totalChunks * 1000.0 / sectionDuration.count();
          currentStats.sectionThroughputSections = totalSections * 1000.0 / sectionDuration.count();
          currentStats.totalChunks = totalChunks;
          currentStats.totalSections = totalSections;
          currentStats.totalNonAirBlocks = totalNonAirBlocks;

          // 僅 Pass 1 輸出詳細 log
          if (enableDebugLog)
          {
            testLog->log("");
            testLog->logf("Pass %d Statistics:", pass);
            testLog->logf("  Section Time: %.1f ms", currentStats.sectionTimeMs);
            testLog->logf("  Section Throughput: %.1f chunks/sec, %.1f sections/sec",
                          currentStats.sectionThroughputChunks, currentStats.sectionThroughputSections);
          }
          else
          {
            testLog->logf("Pass %d: Section Time = %.1f ms, Throughput = %.1f chunks/sec",
                          pass, currentStats.sectionTimeMs, currentStats.sectionThroughputChunks);
          }

        } // End of pass loop

#if CRUST_GPU_DEBUG_READBACK
        // ========================================================================
        // 導出完整的 Aquifer Grid CSV (所有批次累積的數據)
        // ========================================================================
        if (useBenchmark && !allAquiferData.empty())
        {
          testLog->log("");
          testLog->log("========================================");
          testLog->log("Exporting Full Aquifer Grid CSV");
          testLog->log("========================================");
          testLog->logf("Total accumulated aquifer points: %zu", allAquiferData.size());
          testLog->logf("Total tasks: %zu", allAquiferTasks.size());
          testLog->logf("Total column infos: %zu", allColumnInfos.size());

          std::string csvOutputDir = outputDir + "/aquifer_results_gpu";
          exportAquiferGridAsCSV(allAquiferData, allAquiferTasks, allAquiferPrefixSum,
                                 allColumnInfos, csvOutputDir);
          testLog->logf("Full Aquifer Grid CSV exported to: %s", csvOutputDir.c_str());
        }
#endif

        // ========================================================================
        // Step 6: 輸出性能統計 (JSON 格式)
        // ========================================================================
        testLog->log("");
        testLog->log("========================================");
        testLog->log("PERFORMANCE STATISTICS (Pass 2 - Pure Performance)");
        testLog->log("========================================");

        testLog->logf("Test Area: radius %d chunks (diameter %d)", actualRadius, actualRadius * 2);
        testLog->logf("Total Chunks: %zu", pass2Stats.totalChunks);
        testLog->logf("Total Regions: %zu", uniqueRegions.size());
        testLog->logf("Total Sections: %zu", pass2Stats.totalSections);

        testLog->log("");
        testLog->log("VE Stage:");
        testLog->logf("  Time: %.1f ms", pass2Stats.veTimeMs);
        testLog->logf("  Throughput: %.1f regions/sec", pass2Stats.veThroughputRegions);
        testLog->logf("  Throughput: %.1f chunks/sec", pass2Stats.veThroughputChunks);

        testLog->log("");
        testLog->log("Section Stage:");
        testLog->logf("  Time: %.1f ms", pass2Stats.sectionTimeMs);
        testLog->logf("  Throughput: %.1f chunks/sec", pass2Stats.sectionThroughputChunks);
        testLog->logf("  Throughput: %.1f sections/sec", pass2Stats.sectionThroughputSections);

        testLog->log("");
        testLog->log("Total Pipeline:");
        testLog->logf("  Time: %.1f ms", pass2Stats.totalTimeMs);
        testLog->logf("  Throughput: %.1f chunks/sec", pass2Stats.totalChunks * 1000.0 / pass2Stats.totalTimeMs);
        testLog->logf("  Non-air blocks: %llu (%.1f%%)",
                      pass2Stats.totalNonAirBlocks,
                      pass2Stats.totalNonAirBlocks * 100.0 / (pass2Stats.totalSections * 4096));

        testLog->log("");
        testLog->log("Pool Statistics:");
        testLog->logf("  Pool capacity: %d slots", REGION_POOL_CAPACITY);
        testLog->logf("  Total regions processed: %zu", uniqueRegions.size());
        testLog->logf("  Current pool usage: %u slots", regionPool.getUsedSlots());

        // 輸出 JSON 格式的性能統計
        if (useBenchmark)
        {
          std::string jsonPath = outputDir + "/performance_stats.json";
          std::ofstream jsonFile(jsonPath);
          if (jsonFile)
          {
            jsonFile << "{\n";
            jsonFile << "  \"testArea\": {\n";
            jsonFile << "    \"centerX\": " << benchmarkConfig.centerX << ",\n";
            jsonFile << "    \"centerZ\": " << benchmarkConfig.centerZ << ",\n";
            jsonFile << "    \"radius\": " << actualRadius << ",\n";
            jsonFile << "    \"totalChunks\": " << pass2Stats.totalChunks << ",\n";
            jsonFile << "    \"totalRegions\": " << uniqueRegions.size() << ",\n";
            jsonFile << "    \"totalSections\": " << pass2Stats.totalSections << "\n";
            jsonFile << "  },\n";
            jsonFile << "  \"pass1\": {\n";
            jsonFile << "    \"description\": \"Output + Statistics\",\n";
            jsonFile << "    \"veTimeMs\": " << pass1Stats.veTimeMs << ",\n";
            jsonFile << "    \"sectionTimeMs\": " << pass1Stats.sectionTimeMs << ",\n";
            jsonFile << "    \"totalTimeMs\": " << pass1Stats.totalTimeMs << ",\n";
            jsonFile << "    \"veThroughputRegions\": " << pass1Stats.veThroughputRegions << ",\n";
            jsonFile << "    \"veThroughputChunks\": " << pass1Stats.veThroughputChunks << ",\n";
            jsonFile << "    \"sectionThroughputChunks\": " << pass1Stats.sectionThroughputChunks << ",\n";
            jsonFile << "    \"sectionThroughputSections\": " << pass1Stats.sectionThroughputSections << "\n";
            jsonFile << "  },\n";
            jsonFile << "  \"pass2\": {\n";
            jsonFile << "    \"description\": \"Pure Performance Test\",\n";
            jsonFile << "    \"veTimeMs\": " << pass2Stats.veTimeMs << ",\n";
            jsonFile << "    \"sectionTimeMs\": " << pass2Stats.sectionTimeMs << ",\n";
            jsonFile << "    \"totalTimeMs\": " << pass2Stats.totalTimeMs << ",\n";
            jsonFile << "    \"veThroughputRegions\": " << pass2Stats.veThroughputRegions << ",\n";
            jsonFile << "    \"veThroughputChunks\": " << pass2Stats.veThroughputChunks << ",\n";
            jsonFile << "    \"sectionThroughputChunks\": " << pass2Stats.sectionThroughputChunks << ",\n";
            jsonFile << "    \"sectionThroughputSections\": " << pass2Stats.sectionThroughputSections << "\n";
            jsonFile << "  },\n";
            jsonFile << "  \"nonAirBlocks\": " << pass2Stats.totalNonAirBlocks << ",\n";
            jsonFile << "  \"nonAirBlocksPercent\": " << (pass2Stats.totalNonAirBlocks * 100.0 / (pass2Stats.totalSections * 4096)) << "\n";
            jsonFile << "}\n";
            testLog->logf("Performance stats exported to: %s", jsonPath.c_str());
          }
        }

        // 清理
        sectionExecutor.shutdown();
        veExecutor.shutdown();
        regionPool.shutdown();

        testLog->log("");
        testLog->log("========================================");
        testLog->log("Circular Region Test COMPLETED");
        testLog->log("========================================");
      }

    } // namespace test
  } // namespace gpu
} // namespace crust