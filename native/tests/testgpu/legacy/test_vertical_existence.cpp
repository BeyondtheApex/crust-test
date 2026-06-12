/**
 * @file test_vertical_existence.cpp
 * @brief 轻量化 VE GPU 执行器测试
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuCommon.h" // For CRUST_GPU_DEBUG_READBACK
#include "gpu/GpuModule.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/legacy/IRGpuExecutor.h"
#include "generator/density_ir.h"
#include <random>
#include <cmath>
#include <cstring>
#include <array>

namespace crust
{
  namespace gpu
  {
    namespace test
    {

      using namespace generator;

      // ============================================================================
      // 测试夹具
      // ============================================================================

      class VerticalExistenceTest : public ::testing::Test
      {
      protected:
        void SetUp() override
        {
          GpuConfig config;
          config.enableValidation = true;
          config.preferDiscreteGpu = true;

          GpuResult result = initializeGpuSystem(config);

          if (result != GpuResult::Success)
          {
            if (result == GpuResult::ErrorVulkanNotAvailable ||
                result == GpuResult::ErrorNoSuitableDevice)
            {
              GTEST_SKIP() << "GPU not available";
            }
            FAIL() << "GPU initialization failed: " << static_cast<int>(result);
          }

          m_gpuAvailable = true;
        }

        void TearDown() override
        {
          if (m_gpuAvailable)
          {
            shutdownGpuSystem();
          }
        }

        bool m_gpuAvailable = false;

        // 辅助方法：创建空节点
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

        // 辅助方法：创建常量节点
        IRNode createConstantNode(double value)
        {
          IRNode node = createNode(IRNodeType::Constant);
          node.data.constant.value = value;
          return node;
        }

        // 辅助方法：创建二元操作节点
        IRNode createBinaryNode(IRNodeType type, uint32_t child1, uint32_t child2)
        {
          IRNode node = createNode(type);
          node.child1 = child1;
          node.child2 = child2;
          return node;
        }

        // 辅助方法：创建常量密度 IR
        std::unique_ptr<DensityIR> createConstantDensityIR(double value)
        {
          auto ir = std::make_unique<DensityIR>();
          ir->nodes.push_back(createConstantNode(value));
          ir->rootIndex = 0;
          return ir;
        }

        // 辅助方法：创建简单密度 IR (y < 64 为固体)
        // 密度 = 64.0 - Y = 64.0 + (-Y)
        // 使用 YClampedGradient 返回 -Y，然后加上 64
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
          ir->nodes.push_back(createBinaryNode(IRNodeType::Add, 1, 0)); // Node 2

          ir->rootIndex = 2;
          return ir;
        }

        /**
         * 创建 VE 所需的 10 个 IR 数组
         *
         * IR 索引:
         * - [0-6]: 7 个 2D 噪声 (TEMPERATURE, HUMIDITY, CONTINENTALNESS, EROSION, RIDGES, SHIFT_X, SHIFT_Z)
         * - [7]: initialDensity (3D, 用于表面高度估算)
         * - [8]: lavaNoise (保留)
         * - [9]: floodedness (保留)
         */
        struct VEIRSet
        {
          std::array<std::unique_ptr<DensityIR>, VerticalExistenceGpuExecutor::IR_COUNT> irs;

          // 获取原始指针数组
          void getPointers(const DensityIR *ptrs[VerticalExistenceGpuExecutor::IR_COUNT]) const
          {
            for (int i = 0; i < VerticalExistenceGpuExecutor::IR_COUNT; ++i)
            {
              ptrs[i] = irs[i].get();
            }
          }
        };

        // 创建简单的 VE IR 集合 (所有 2D 噪声返回常量)
        VEIRSet createSimpleVEIRs()
        {
          VEIRSet set;

          // 7 个 2D 噪声：返回不同的常量值
          // TEMPERATURE = 0
          set.irs[0] = createConstantDensityIR(0.5);
          // HUMIDITY = 1
          set.irs[1] = createConstantDensityIR(0.3);
          // CONTINENTALNESS = 2
          set.irs[2] = createConstantDensityIR(0.8);
          // EROSION = 3
          set.irs[3] = createConstantDensityIR(0.4);
          // RIDGES = 4
          set.irs[4] = createConstantDensityIR(0.6);
          // SHIFT_X = 5
          set.irs[5] = createConstantDensityIR(0.0);
          // SHIFT_Z = 6
          set.irs[6] = createConstantDensityIR(0.0);

          // initialDensity = 7 (使用 y < 64 的简单密度)
          set.irs[7] = createSimpleDensityIR();

          // lavaNoise = 8 (保留，返回 0)
          set.irs[8] = createConstantDensityIR(0.0);

          // floodedness = 9 (保留，返回 0)
          set.irs[9] = createConstantDensityIR(0.0);

          return set;
        }
      };

      // ============================================================================
      // VerticalExistenceGpuExecutor 测试
      // ============================================================================

      TEST_F(VerticalExistenceTest, VerticalExistenceExecutor_Initialize)
      {
        if (!m_gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }

        // 创建完整的 11 IR 集合
        VEIRSet irSet = createSimpleVEIRs();
        const DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
        irSet.getPointers(veIRs);

        VerticalExistenceGpuExecutor executor;
        VerticalExistenceExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;

        GpuResult result = executor.initialize(veIRs, config);
        EXPECT_EQ(result, GpuResult::Success) << "Initialize failed with result: " << static_cast<int>(result);
        EXPECT_TRUE(executor.isInitialized());

        executor.shutdown();
      }

      TEST_F(VerticalExistenceTest, VerticalExistenceExecutor_InitializeShutdownCycle)
      {
        if (!m_gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }

        VerticalExistenceGpuExecutor executor;
        VerticalExistenceExecutorConfig config;

        // 多次初始化/关闭
        for (int i = 0; i < 3; i++)
        {
          // 每次循环创建新的 IR 集合
          VEIRSet irSet = createSimpleVEIRs();
          const DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
          irSet.getPointers(veIRs);

          GpuResult result = executor.initialize(veIRs, config);
          EXPECT_EQ(result, GpuResult::Success) << "Iteration " << i;
          EXPECT_TRUE(executor.isInitialized());
          executor.shutdown();
          EXPECT_FALSE(executor.isInitialized());
        }
      }

      // ============================================================================
      // LightweightVEResult 测试
      // ============================================================================

      TEST_F(VerticalExistenceTest, LightweightVEResult_BasicOperations)
      {
        LightweightVEResult result;
        result.clear();

        // 测试初始状态
        EXPECT_FALSE(result.isValid());
        EXPECT_EQ(result.surfaceY, 0);
        EXPECT_EQ(result.flags, 0);

        // 设置有效结果
        result.surfaceY = 64;
        result.surfaceSectionY = 4;
        result.flags = LightweightVEResult::VE_FLAG_VALID | LightweightVEResult::VE_FLAG_HAS_SURFACE;
        result.cache2dSlot = 0;

        EXPECT_TRUE(result.isValid());
        EXPECT_EQ(result.surfaceY, 64);
        EXPECT_EQ(result.surfaceSectionY, 4);
        EXPECT_EQ(result.cache2dSlot, 0);
      }

      TEST_F(VerticalExistenceTest, LightweightVEResult_DeepDarkFlag)
      {
        LightweightVEResult result;
        result.clear();

        // 设置 Deep Dark 标志
        result.flags = LightweightVEResult::VE_FLAG_VALID | LightweightVEResult::VE_FLAG_DEEP_DARK;

        EXPECT_TRUE(result.isValid());
        EXPECT_TRUE((result.flags & LightweightVEResult::VE_FLAG_DEEP_DARK) != 0);
      }

      // ============================================================================
      // 实际执行测试 - 验证 GPU 计算和 SSBO 数据填充
      // ============================================================================

      TEST_F(VerticalExistenceTest, ExecuteClassify_ConstantNoises)
      {
        if (!m_gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }

        // 创建常量 IR 集合，每个 2D 噪声返回不同常量
        VEIRSet irSet = createSimpleVEIRs();
        const DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
        irSet.getPointers(veIRs);

        // 初始化执行器
        VerticalExistenceGpuExecutor executor;
        VerticalExistenceExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;

        GpuResult result = executor.initialize(veIRs, config);
        ASSERT_EQ(result, GpuResult::Success) << "Initialize failed";

        // 创建真实的 Region Pool (容量=4, 无自定义噪声)
        GpuRegionCache2DPool regionPool;
        bool poolInitResult = regionPool.initialize(4, 0);
        ASSERT_TRUE(poolInitResult) << "Region Pool initialization failed";

        // 设置 Region Pool 到执行器
        executor.setRegionCache2DPool(&regionPool);

        // 为 Region (0,0) 分配 Slot
        uint32_t slot = regionPool.allocateSlot(RegionPos{0, 0});
        ASSERT_NE(slot, REGION_INVALID_SLOT) << "Failed to allocate slot";

        // 创建输出数据结构 (Region 有 9 个 Chunk)
        std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION> outputData;
        for (auto &data : outputData)
        {
          data.lightweightResult.clear();
          data.cache2dGrid.clear();
          data.computed = false;
        }

        // 创建 Region 请求 (Region 0,0)
        VerticalExistenceRequest request;
        request.regionX = 0;
        request.regionZ = 0;
        request.regionSlot = static_cast<int32_t>(slot); // 使用真实 Slot，写入 Pool
        for (uint32_t i = 0; i < VE_CHUNKS_PER_REGION; i++)
        {
          request.outputs[i] = &outputData[i];
        }

        // 执行计算
        result = executor.executeClassify(&request, 1);
        ASSERT_EQ(result, GpuResult::Success) << "ExecuteClassify failed";

        // 打印调试信息 - 显示原始 buffer 数据
        std::cout << "\n=== Debug Output ===\n";
        for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
        {
          const auto &data = outputData[chunkIdx];
          std::cout << "Chunk " << chunkIdx << ": computed=" << data.computed
                    << ", surfaceY=" << data.lightweightResult.surfaceY
                    << "\n  Noise values: ";
          for (uint32_t n = 0; n < 8; n++)
          {
            std::cout << "[" << n << "]=" << data.cache2dGrid.data[n][0] << " ";
          }
          std::cout << "\n";
        }

        // 打印原始 buffer 结构分析
        std::cout << "\n=== Raw Data Analysis ===\n";
        const float *rawData = reinterpret_cast<const float *>(&outputData[0]);
        std::cout << "VerticalExistenceData size: " << sizeof(VerticalExistenceData) << " bytes\n";
        std::cout << "LightweightVEResult offset: 0\n";
        std::cout << "Cache2DGrid offset: " << offsetof(VerticalExistenceData, cache2dGrid) << "\n";
        std::cout << "Cache2DGrid size: " << sizeof(Cache2DGrid) << " bytes\n";

        // 检查 Chunk 5 和 Chunk 6 的边界
        std::cout << "\n=== Chunk 5/6 Boundary ===\n";
        const float *chunk5Data = reinterpret_cast<const float *>(&outputData[5].cache2dGrid);
        const float *chunk6Data = reinterpret_cast<const float *>(&outputData[6].cache2dGrid);
        std::cout << "Chunk 5 cache2dGrid @ " << (void *)chunk5Data << "\n";
        std::cout << "Chunk 6 cache2dGrid @ " << (void *)chunk6Data << "\n";
        std::cout << "Distance: " << ((char *)chunk6Data - (char *)chunk5Data) << " bytes\n";
        std::cout << "===================\n";

        // 期望值 (11 个噪声: 7 标准 + 4 Large Biomes)
        // Large Biomes 噪声使用与标准噪声相同的常数 IR, 预期值也相同
        const float expectedValues[] = {
            0.5f, // TEMPERATURE
            0.3f, // HUMIDITY
            0.8f, // CONTINENTALNESS
            0.4f, // EROSION
            0.6f, // RIDGES
            0.0f, // SHIFT_X
            0.0f, // SHIFT_Z
            // Large Biomes (7-10): 常数 IR 返回 0
            0.0f, // LARGE_TEMPERATURE
            0.0f, // LARGE_HUMIDITY
            0.0f, // LARGE_CONTINENTALNESS
            0.0f  // LARGE_EROSION
        };
        static_assert(sizeof(expectedValues) / sizeof(float) == Cache2DGrid::NUM_NOISES,
                      "expectedValues size must match NUM_NOISES");

        // 验证所有 9 个 Chunk
        for (uint32_t chunkIdx = 0; chunkIdx < VE_CHUNKS_PER_REGION; chunkIdx++)
        {
          const auto &data = outputData[chunkIdx];
          EXPECT_TRUE(data.computed) << "Chunk " << chunkIdx << " not computed";

          for (uint32_t noiseIdx = 0; noiseIdx < Cache2DGrid::NUM_NOISES; noiseIdx++)
          {
            float actual = data.cache2dGrid.data[noiseIdx][0];
            float expected = expectedValues[noiseIdx];
            EXPECT_NEAR(actual, expected, 1e-4f)
                << "Chunk " << chunkIdx << ", Noise " << noiseIdx
                << ": expected " << expected << ", got " << actual;
          }
        }

#if CRUST_GPU_DEBUG_READBACK
        // 验证 Pool 数据 (Shader 写入 Region Pool 的数据)
        void *poolData = regionPool.getSlotMappedPtr(slot);
        if (poolData != nullptr)
        {
          const float *poolFloats = reinterpret_cast<const float *>(poolData);
          std::cout << "\n=== Pool Data Verification ===\n";
          // 第一个 Chunk (localX=0, localZ=0) 的第一个噪声值
          float poolTemp = poolFloats[0]; // TEMPERATURE at point 0
          std::cout << "Pool Slot " << slot << " Chunk 0 TEMP[0] = " << poolTemp << "\n";
          EXPECT_NEAR(poolTemp, 0.5f, 1e-4f) << "Pool data mismatch";
          std::cout << "==============================\n";
        }
#endif

        regionPool.shutdown();
        executor.shutdown();
      }

      TEST_F(VerticalExistenceTest, ExecuteClassify_MultipleRegions)
      {
        if (!m_gpuAvailable)
        {
          GTEST_SKIP() << "GPU not available";
        }

        VEIRSet irSet = createSimpleVEIRs();
        const DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
        irSet.getPointers(veIRs);

        VerticalExistenceGpuExecutor executor;
        VerticalExistenceExecutorConfig config;
        config.minWorldY = -64;
        config.maxWorldY = 320;

        GpuResult result = executor.initialize(veIRs, config);
        ASSERT_EQ(result, GpuResult::Success);

        // 创建真实的 Region Pool (容量=8, 无自定义噪声)
        GpuRegionCache2DPool regionPool;
        bool poolInitResult = regionPool.initialize(8, 0);
        ASSERT_TRUE(poolInitResult) << "Region Pool initialization failed";

        // 设置 Region Pool 到执行器
        executor.setRegionCache2DPool(&regionPool);

        // 创建多个 Region 请求
        constexpr size_t NUM_REGIONS = 4;
        std::array<std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION>, NUM_REGIONS> allOutputData;
        std::array<VerticalExistenceRequest, NUM_REGIONS> requests;
        std::array<uint32_t, NUM_REGIONS> slots;

        // 设置 4 个不同位置的 Region
        const int32_t regionCoords[][2] = {{0, 0}, {1, 0}, {0, 1}, {-1, -1}};

        for (size_t r = 0; r < NUM_REGIONS; r++)
        {
          // 为每个 Region 分配 Slot
          slots[r] = regionPool.allocateSlot(RegionPos{regionCoords[r][0], regionCoords[r][1]});
          ASSERT_NE(slots[r], REGION_INVALID_SLOT) << "Failed to allocate slot for region " << r;

          for (auto &data : allOutputData[r])
          {
            data.lightweightResult.clear();
            data.cache2dGrid.clear();
            data.computed = false;
          }

          requests[r].regionX = regionCoords[r][0];
          requests[r].regionZ = regionCoords[r][1];
          requests[r].regionSlot = static_cast<int32_t>(slots[r]); // 使用真实 Slot
          for (uint32_t i = 0; i < VE_CHUNKS_PER_REGION; i++)
          {
            requests[r].outputs[i] = &allOutputData[r][i];
          }
        }

        // 批量执行
        result = executor.executeClassify(requests.data(), NUM_REGIONS);
        ASSERT_EQ(result, GpuResult::Success) << "Batch executeClassify failed";

        // Debug: 打印所有 Region 的第一个 Chunk 的第一个噪声值
        std::printf("\n=== MultiRegion Debug ===\n");
        for (size_t r = 0; r < NUM_REGIONS; r++)
        {
          float temp = allOutputData[r][0].cache2dGrid.data[Cache2DGrid::TEMPERATURE][0];
          std::printf("Region %zu Chunk 0: computed=%d, TEMP=%.4f (raw bytes: %08X)\n",
                      r, allOutputData[r][0].computed ? 1 : 0, temp,
                      *reinterpret_cast<const uint32_t *>(&temp));
        }
        std::printf("=========================\n\n");
        std::fflush(stdout);

        // 验证所有 Region 的输出
        for (size_t r = 0; r < NUM_REGIONS; r++)
        {
          for (uint32_t c = 0; c < VE_CHUNKS_PER_REGION; c++)
          {
            EXPECT_TRUE(allOutputData[r][c].computed)
                << "Region " << r << " Chunk " << c << " not computed";

            // 常量噪声应该在所有位置产生相同的值
            float temp = allOutputData[r][c].cache2dGrid.data[Cache2DGrid::TEMPERATURE][0];
            EXPECT_NEAR(temp, 0.5f, 1e-4f)
                << "Region " << r << " Chunk " << c << " TEMPERATURE mismatch";
          }
        }

#if CRUST_GPU_DEBUG_READBACK
        // 验证 Pool 数据
        std::printf("\n=== Pool Data Verification ===\n");
        for (size_t r = 0; r < NUM_REGIONS; r++)
        {
          void *poolData = regionPool.getSlotMappedPtr(slots[r]);
          if (poolData != nullptr)
          {
            const float *poolFloats = reinterpret_cast<const float *>(poolData);
            float poolTemp = poolFloats[0]; // TEMPERATURE at point 0
            std::printf("Region %zu Pool Slot %u TEMP[0] = %.4f\n", r, slots[r], poolTemp);
            EXPECT_NEAR(poolTemp, 0.5f, 1e-4f) << "Pool data mismatch for region " << r;
          }
        }
        std::printf("==============================\n\n");
        std::fflush(stdout);
#endif

        regionPool.shutdown();
        executor.shutdown();
      }

    } // namespace test
  } // namespace gpu
} // namespace crust
