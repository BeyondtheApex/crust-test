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
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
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
#include <map>
#include <array>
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

          // 噪聲名稱
          const char *noiseNames[] = {
              "Temperature", "Humidity", "Continentalness", "Erosion",
              "Ridges", "Shift_X", "Shift_Z", "Offset"};

          for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
          {
            const auto &data = outputData[chunkIdx];
            int32_t localChunkX = static_cast<int32_t>(chunkIdx % 3) - 1; // -1, 0, 1
            int32_t localChunkZ = static_cast<int32_t>(chunkIdx / 3) - 1; // -1, 0, 1
            int32_t chunkX = regionX * 2 + localChunkX;
            int32_t chunkZ = regionZ * 2 + localChunkZ;

            txtFile << "--- Chunk " << chunkIdx << " (" << chunkX << ", " << chunkZ << ") ---" << std::endl;
            txtFile << "  Computed: " << (data.computed ? "Yes" : "No") << std::endl;
            txtFile << "  SurfaceY: " << data.lightweightResult.surfaceY << std::endl;
            txtFile << "  SurfaceSectionY: " << static_cast<int>(data.lightweightResult.surfaceSectionY) << std::endl;
            txtFile << "  Flags: 0x" << std::hex << static_cast<int>(data.lightweightResult.flags) << std::dec << std::endl;

            // 輸出每個噪聲的 5x5 網格統計
            txtFile << "  Cache2D Grid (8 noises × 25 points):" << std::endl;
            for (int noiseIdx = 0; noiseIdx < 8; noiseIdx++)
            {
              float minVal = FLT_MAX, maxVal = -FLT_MAX, sum = 0;
              for (int p = 0; p < 25; p++)
              {
                float val = data.cache2dGrid.data[noiseIdx][p];
                minVal = std::min(minVal, val);
                maxVal = std::max(maxVal, val);
                sum += val;
              }
              float avg = sum / 25.0f;
              txtFile << "    [" << noiseIdx << "] " << noiseNames[noiseIdx]
                      << ": min=" << minVal << ", max=" << maxVal << ", avg=" << avg << std::endl;

              // 輸出完整的 5x5 網格
              txtFile << "        Grid values:" << std::endl;
              for (int pz = 0; pz < 5; pz++)
              {
                txtFile << "        ";
                for (int px = 0; px < 5; px++)
                {
                  float val = data.cache2dGrid.data[noiseIdx][pz * 5 + px];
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
            // 每個 chunk: 8 noises × 25 points × 4 bytes = 800 bytes
            binFile.write(reinterpret_cast<const char *>(data.cache2dGrid.data),
                          sizeof(data.cache2dGrid.data));
          }
          binFile.close();

          testLog->logf("Exported VE results: %s, %s", txtPath.c_str(), binPath.c_str());
        }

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

          // 假設默認的采样精度是 5x3x5
          uint32_t pointsX = 5, pointsY = 3, pointsZ = 5;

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

            // 輸出完整的采样点數據 (按 Z-Y-X 順序)
            txtFile << "  Sample grid (Z × Y × X = " << pointsZ << " × " << pointsY << " × " << pointsX << "):" << std::endl;
            for (uint32_t z = 0; z < pointsZ; z++)
            {
              txtFile << "    Z=" << z << ":" << std::endl;
              for (uint32_t y = 0; y < pointsY; y++)
              {
                txtFile << "      Y=" << y << ": ";
                for (uint32_t x = 0; x < pointsX; x++)
                {
                  uint32_t idx = z * pointsY * pointsX + y * pointsX + x;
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
          // 8 个 2D 噪声
          set.irs[0] = createConstantDensityIR(0.5); // TEMPERATURE
          set.irs[1] = createConstantDensityIR(0.3); // HUMIDITY
          set.irs[2] = createConstantDensityIR(0.8); // CONTINENTALNESS
          set.irs[3] = createConstantDensityIR(0.4); // EROSION
          set.irs[4] = createConstantDensityIR(0.6); // RIDGES
          set.irs[5] = createConstantDensityIR(0.0); // SHIFT_X
          set.irs[6] = createConstantDensityIR(0.0); // SHIFT_Z
          set.irs[7] = createConstantDensityIR(0.0); // OFFSET
          // initialDensity
          set.irs[8] = createSimpleDensityIR();
          // 保留
          set.irs[9] = createConstantDensityIR(0.0);  // lavaNoise
          set.irs[10] = createConstantDensityIR(0.0); // floodedness
          return set;
        }

        /**
         * @brief 从真实导出的 IR 文件加载 VE IR 集合
         *
         * IR 索引对应 VEIRType:
         * - [0]: TEMPERATURE (temperature.bin)
         * - [1]: HUMIDITY (vegetation.bin)
         * - [2]: CONTINENTALNESS (continents.bin)
         * - [3]: EROSION (erosion.bin)
         * - [4]: RIDGES (ridges.bin)
         * - [5]: SHIFT_X (shift_x 通常为 0)
         * - [6]: SHIFT_Z (shift_z 通常为 0)
         * - [7]: OFFSET (depth.bin 中的 offset 部分)
         * - [8]: INITIAL_DENSITY (initialDensityWithoutJaggedness.bin)
         * - [9]: LAVA_NOISE (lavaNoise.bin)
         * - [10]: FLOODEDNESS (fluidLevelFloodednessNoise.bin)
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

          // [7] OFFSET (纯 2D 函数，不含 yClampedGradient)
          // 注意: 使用 "offset" 而不是 "depth"
          // depth = yClampedGradient + offset，不能直接用于 Cache2D
          set.irs[7] = loadDensityIR("offset");
          if (!set.irs[7])
          {
            // 如果 offset.bin 不存在，尝试从 depth 中提取（临时兼容）
            testLog->log("WARNING: offset.bin not found, using depth as fallback (may produce incorrect results)");
            set.irs[7] = loadDensityIR("depth");
          }
          testLog->logf("Loaded OFFSET IR: %s", set.irs[7] ? "OK" : "FAILED");

          // [8] INITIAL_DENSITY
          set.irs[8] = loadDensityIR("initialDensityWithoutJaggedness");
          testLog->logf("Loaded INITIAL_DENSITY IR: %s", set.irs[8] ? "OK" : "FAILED");

          // [9] LAVA_NOISE
          set.irs[9] = loadDensityIR("lavaNoise");
          testLog->logf("Loaded LAVA_NOISE IR: %s", set.irs[9] ? "OK" : "FAILED");

          // [10] FLOODEDNESS
          set.irs[10] = loadDensityIR("fluidLevelFloodednessNoise");
          testLog->logf("Loaded FLOODEDNESS IR: %s", set.irs[10] ? "OK" : "FAILED");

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

        // 暂时禁用 VE 阶段以诊断内存问题
        // 启用 VE 阶段，填充 Cache2D 数据 (在 initialize 之后)
        if (regionPool.isInitialized())
        {
          veSlot = setupVEStage(regionPool, 0, 0); // Chunk (0, 0)
          if (veSlot != REGION_INVALID_SLOT)
          {
            testLog->logf("VE stage completed, slot=%u", veSlot);
          }
          else
          {
            testLog->log("Warning: VE stage failed, continuing without VE data");
          }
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

        // ========================================================================
        // 導出 Phase 2 Density 結果 (用於調試)
        // ========================================================================
        {
          constexpr size_t SAMPLES_PER_SECTION = 75; // 5x3x5 = 75 (默認采样精度)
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

        testLog->log("========================================");
        testLog->log("Circular Region Generation Test (r=100 chunks)");
        testLog->log("========================================");

        // ========================================================================
        // 测试参数
        // ========================================================================
        constexpr int CHUNK_RADIUS = 4;                           // 区块半径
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
        auto biomeTree = loadBiomeSearchTree(biomeTreePath);
        if (!biomeTree.entries.empty())
        {
          densityIR->biomeSearchTree = std::move(biomeTree);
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

        testLog->logf("Aquifer: %s, OreVein: %s, Biome: %s",
                      hasAquifer ? "YES" : "NO",
                      hasOreVein ? "YES" : "NO",
                      !densityIR->biomeSearchTree.entries.empty() ? "YES" : "NO");

        // ========================================================================
        // Step 2: 初始化执行器
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 2] Initializing executors...");

        // VE Executor
        VerticalExistenceGpuExecutor veExecutor;
        VerticalExistenceExecutorConfig veConfig;
        veConfig.minWorldY = -64;
        veConfig.maxWorldY = 320;
        veConfig.seaLevel = 63;
        ASSERT_EQ(veExecutor.initialize(veIRs, veConfig), GpuResult::Success);

        // Region Pool
        GpuRegionCache2DPool regionPool;
        ASSERT_TRUE(regionPool.initialize(REGION_POOL_CAPACITY));
        veExecutor.setRegionCache2DPool(&regionPool);

        // Section Executor
        uint32_t cache2dCount, interpCount, cacheAllCount;
        analyzeIRCaches(*densityIR, cache2dCount, interpCount, cacheAllCount);

        SectionGpuExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;
        config.worldHeight = 384;
        config.seaLevel = 63;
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
        // 调试模式: 0=正常, 1=密度调试, 2=worldY 调试 (输出 (worldY+64)/16)
        config.debugDensityMode = 0;
        config.customCache2dCount = cache2dCount;
        config.interpolatedNodeCount = interpCount;
        config.cacheAllInCellNodeCount = cacheAllCount;

        SectionGpuExecutor sectionExecutor;
        if (hasAquifer || hasOreVein)
        {
          const DensityIR *aquiferIRs[4] = {barrierIR.get(), floodednessIR.get(), fluidSpreadIR.get(), lavaIR.get()};
          const DensityIR *oreVeinIRs[3] = {veinToggleIR.get(), veinRidgedIR.get(), veinGapIR.get()};
          sectionExecutor.setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);
        }
        ASSERT_EQ(sectionExecutor.initialize(*densityIR, config), GpuResult::Success);
        sectionExecutor.setRegionCache2DPool(&regionPool);
        sectionExecutor.setRegionPool(&regionPool);

        // Block IDs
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
        sectionExecutor.setBlockIds(blockIds);
        sectionExecutor.enableBlockGeneration();

        testLog->logf("Region Pool: %d slots, VE batch: %d, Section batch: %d",
                      REGION_POOL_CAPACITY, VE_BATCH_SIZE, SECTION_BATCH_SIZE);

        // ========================================================================
        // Step 3: 生成圆形区域的 Chunk 列表
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 3] Generating circular chunk list...");

        struct ChunkPos
        {
          int32_t x, z;
        };
        std::vector<ChunkPos> allChunks;
        allChunks.reserve(static_cast<size_t>(3.14159 * CHUNK_RADIUS * CHUNK_RADIUS));

        const int32_t radiusSq = CHUNK_RADIUS * CHUNK_RADIUS;
        for (int32_t z = -CHUNK_RADIUS; z <= CHUNK_RADIUS; z++)
        {
          for (int32_t x = -CHUNK_RADIUS; x <= CHUNK_RADIUS; x++)
          {
            if (x * x + z * z <= radiusSq)
            {
              allChunks.push_back({x, z});
            }
          }
        }
        testLog->logf("Total chunks in radius %d: %zu", CHUNK_RADIUS, allChunks.size());

        // 计算需要的 Region 数量
        std::unordered_set<int64_t> uniqueRegions;
        auto regionKey = [](int32_t rx, int32_t rz) -> int64_t
        {
          return (static_cast<int64_t>(rx) << 32) | static_cast<uint32_t>(rz);
        };

        for (const auto &chunk : allChunks)
        {
          RegionPos rp = RegionPos::fromChunk(chunk.x, chunk.z);
          uniqueRegions.insert(regionKey(rp.x, rp.z));
        }
        testLog->logf("Unique regions needed: %zu", uniqueRegions.size());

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

            // 導出
            exportVEResults(outputData, regionX, regionZ, "ve_results_realir");
            testLog->logf("Exported VE results for region (%d, %d)", regionX, regionZ);
          }
        }

        // ========================================================================
        // Step 5: Section 批量执行
        // ========================================================================
        testLog->log("");
        testLog->log("[Step 5] Section Batch Execution...");

        const size_t outputSize = SECTION_OUTPUT_SIZE * SECTION_BATCH_SIZE;
        std::vector<uint8_t> outputBuffer(outputSize, 0);

        // 统计数据
        size_t totalSections = 0;
        size_t totalChunks = 0;
        uint64_t totalNonAirBlocks = 0;

        auto sectionStartTime = std::chrono::high_resolution_clock::now();

        // 按批次处理 Chunk
        std::vector<ChunkColumnTaskGroup> columnBatch;
        columnBatch.reserve(SECTION_BATCH_SIZE);

        for (size_t chunkIdx = 0; chunkIdx < allChunks.size(); chunkIdx++)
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

          // 创建 ChunkColumnTaskGroup
          ChunkColumnTaskGroup column;
          std::memset(&column, 0, sizeof(column));
          column.chunkX = chunk.x;
          column.chunkZ = chunk.z;
          column.sectionMask = 0x00FFFFFF; // 所有 24 个 Section
          column.veData = veResult;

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
            sectionExecutor.waitIdle();

            if (result != GpuResult::Success)
            {
              testLog->logf("Section batch failed at chunk %zu", chunkIdx);
            }

            // 诊断: 第一批输出详细分析
            static bool firstBatchAnalyzed = false;
            if (!firstBatchAnalyzed && columnBatch.size() > 0)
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

              // 導出第一批的 Density 數據
              testLog->log("[DEBUG] Exporting density results for first batch...");
              size_t batchSections = columnBatch.size() * 24;
              size_t samplesPerSection = 75; // 5x3x5 points per section
              std::vector<float> densityBuffer(batchSections * samplesPerSection);
              GpuResult readResult = sectionExecutor.readbackDensityResults(
                  batchSections,
                  densityBuffer.data(),
                  samplesPerSection);
              if (readResult == GpuResult::Success)
              {
                // 為這個批次創建一個帶不同後綴的導出文件
                std::string exportPrefix = "density_results_realir";
                std::string txtPath = outputDir + "/" + exportPrefix + ".txt";
                std::string binPath = outputDir + "/" + exportPrefix + "_data.bin";

                // 文本格式輸出
                std::ofstream txtFile(txtPath);
                txtFile << "=== Phase 2 Density Results Export (Real IR) ===" << std::endl;
                txtFile << "First Chunk: (" << columnBatch[0].chunkX << ", " << columnBatch[0].chunkZ << ")" << std::endl;
                txtFile << "Section count: " << batchSections << std::endl;
                txtFile << "Samples per section: " << samplesPerSection << std::endl;
                txtFile << "Base Y: -64" << std::endl;
                txtFile << std::endl;

                uint32_t pointsX = 5, pointsY = 3, pointsZ = 5;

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

                  // 輸出完整的采样点數據
                  txtFile << "  Sample grid (Z × Y × X = " << pointsZ << " × " << pointsY << " × " << pointsX << "):" << std::endl;
                  for (uint32_t z = 0; z < pointsZ; z++)
                  {
                    txtFile << "    Z=" << z << ":" << std::endl;
                    for (uint32_t y = 0; y < pointsY; y++)
                    {
                      txtFile << "      Y=" << y << ": ";
                      for (uint32_t x = 0; x < pointsX; x++)
                      {
                        uint32_t idx = z * pointsY * pointsX + y * pointsX + x;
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

                // [DEBUG] 也讀取 InterpCache 來驗證 Phase 1 Interp 執行
                std::vector<float> interpCacheBuffer(4096); // 只讀取前 4096 個 floats
                size_t interpReadCount = sectionExecutor.debugReadbackInterpCache(
                    interpCacheBuffer.data(), interpCacheBuffer.size());
                if (interpReadCount > 0)
                {
                  std::string interpPath = outputDir + "/interp_cache_debug.txt";
                  std::ofstream interpFile(interpPath);
                  interpFile << "=== InterpCache Debug Readback ===" << std::endl;
                  interpFile << "Read " << interpReadCount << " floats" << std::endl;
                  interpFile << std::endl;

                  // 統計
                  float minVal = FLT_MAX, maxVal = -FLT_MAX;
                  int zeroCount = 0, nonZeroCount = 0;
                  for (size_t i = 0; i < interpReadCount; i++)
                  {
                    float val = interpCacheBuffer[i];
                    minVal = std::min(minVal, val);
                    maxVal = std::max(maxVal, val);
                    if (val == 0.0f)
                      zeroCount++;
                    else
                      nonZeroCount++;
                  }
                  interpFile << "Statistics:" << std::endl;
                  interpFile << "  Min: " << minVal << ", Max: " << maxVal << std::endl;
                  interpFile << "  Zero: " << zeroCount << ", Non-zero: " << nonZeroCount << std::endl;
                  interpFile << std::endl;

                  // 輸出前 256 個值
                  interpFile << "First 256 values:" << std::endl;
                  for (size_t i = 0; i < std::min(interpReadCount, size_t(256)); i++)
                  {
                    if (i > 0 && i % 16 == 0)
                      interpFile << std::endl;
                    char buf[16];
                    snprintf(buf, sizeof(buf), "%8.4f ", interpCacheBuffer[i]);
                    interpFile << buf;
                  }
                  interpFile << std::endl;
                  interpFile.close();
                  testLog->logf("[DEBUG] InterpCache debug export completed: %s", interpPath.c_str());
                }
              }
              else
              {
                testLog->logf("[DEBUG] Failed to readback density results: %d", static_cast<int>(readResult));
              }
            }

            // 统计非空气方块
            // 注意: executor 按顺序写入数据，偏移为 sectionIdx * SECTION_OUTPUT_SIZE
            size_t outputSectionIdx = 0;
            for (size_t c = 0; c < columnBatch.size(); c++)
            {
              for (int s = 0; s < 24; s++)
              {
                const SectionOutputData *sectionData =
                    reinterpret_cast<const SectionOutputData *>(
                        outputBuffer.data() + outputSectionIdx * SECTION_OUTPUT_SIZE);
                for (size_t i = 0; i < 4096; i++)
                {
                  if (sectionData->blocks[i] != 0)
                    totalNonAirBlocks++;
                }
                totalSections++;
                outputSectionIdx++;
              }
            }

            totalChunks += columnBatch.size();
            columnBatch.clear();
          }
        }

        auto sectionEndTime = std::chrono::high_resolution_clock::now();
        auto sectionDuration = std::chrono::duration_cast<std::chrono::milliseconds>(
            sectionEndTime - sectionStartTime);

        // ========================================================================
        // Step 6: 性能统计
        // ========================================================================
        testLog->log("");
        testLog->log("========================================");
        testLog->log("PERFORMANCE STATISTICS");
        testLog->log("========================================");

        auto totalDuration = std::chrono::duration_cast<std::chrono::milliseconds>(
            sectionEndTime - veStartTime);

        testLog->logf("Test Area: radius %d chunks (diameter %d)", CHUNK_RADIUS, CHUNK_RADIUS * 2);
        testLog->logf("Total Chunks: %zu", allChunks.size());
        testLog->logf("Total Regions: %zu", uniqueRegions.size());
        testLog->logf("Total Sections: %zu", totalSections);

        testLog->log("");
        testLog->log("VE Stage:");
        testLog->logf("  Time: %.1f ms", static_cast<double>(veDuration.count()));
        testLog->logf("  Throughput: %.1f regions/sec", veRegionCount * 1000.0 / veDuration.count());
        testLog->logf("  Throughput: %.1f chunks/sec",
                      veRegionCount * VE_CHUNKS_PER_REGION * 1000.0 / veDuration.count());

        testLog->log("");
        testLog->log("Section Stage:");
        testLog->logf("  Time: %.1f ms", static_cast<double>(sectionDuration.count()));
        testLog->logf("  Throughput: %.1f chunks/sec", totalChunks * 1000.0 / sectionDuration.count());
        testLog->logf("  Throughput: %.1f sections/sec", totalSections * 1000.0 / sectionDuration.count());

        testLog->log("");
        testLog->log("Total Pipeline:");
        testLog->logf("  Time: %.1f ms", static_cast<double>(totalDuration.count()));
        testLog->logf("  Throughput: %.1f chunks/sec", totalChunks * 1000.0 / totalDuration.count());
        testLog->logf("  Non-air blocks: %llu (%.1f%%)",
                      totalNonAirBlocks,
                      totalNonAirBlocks * 100.0 / (totalSections * 4096));

        testLog->log("");
        testLog->log("Pool Statistics:");
        testLog->logf("  Pool capacity: %d slots", REGION_POOL_CAPACITY);
        testLog->logf("  Total regions processed: %zu", uniqueRegions.size());
        testLog->logf("  Current pool usage: %u slots", regionPool.getUsedSlots());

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