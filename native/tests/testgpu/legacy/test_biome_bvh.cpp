/**
 * @file test_biome_bvh.cpp
 * @brief Quantized BVH 构建和搜索测试
 */

#include <gtest/gtest.h>
#include "gpu/biome_bvh.h"
#include "generator/density_ir.h"
#include <random>
#include <chrono>
#include <fstream>
#include <iostream>
#include <array>
#include <filesystem>

namespace fs = std::filesystem;

using namespace crust::gpu;
using namespace crust::generator;

// ============================================================================
// 测试辅助函数
// ============================================================================

namespace {

/**
 * @brief 加载 BiomeSearchTree 二进制数据
 */
BiomeSearchTree loadBiomeTreeBVH(const std::string& binPath) {
    BiomeSearchTree tree;
    
    std::ifstream file(binPath, std::ios::binary);
    if (!file) return tree;
    
    file.seekg(0, std::ios::end);
    size_t fileSize = file.tellg();
    file.seekg(0, std::ios::beg);
    
    if (fileSize == 0 || fileSize % sizeof(BiomeEntry) != 0) return tree;
    
    size_t entryCount = fileSize / sizeof(BiomeEntry);
    tree.entries.resize(entryCount);
    file.read(reinterpret_cast<char*>(tree.entries.data()), fileSize);
    
    return tree;
}

} // anonymous namespace

// ============================================================================
// 测试固件
// ============================================================================

class BiomeBVHTest : public ::testing::Test {
protected:
    void SetUp() override {
        std::cout << std::endl;  // 测试输出换行
        
        // 尝试加载真实 biome 数据
        std::vector<std::string> possiblePaths = {
            "ir_export",
            "../ir_export",
            "../../ir_export",
            "../../../ir_export",
            "../../../../ir_export",
            "../../../../../run/crust_dumps/ir_export",
            "../../../testir/ir_export",
            "../../testir/ir_export",
            "../../../testir/build/bin/ir_export"
        };
        
        for (const auto& path : possiblePaths) {
            std::string binPath = path + "/biomeSearchTree.bin";
            if (fs::exists(binPath)) {
                realTree = loadBiomeTreeBVH(binPath);
                if (!realTree.entries.empty()) {
                    hasRealData = true;
                    break;
                }
            }
        }
    }
    
    BiomeSearchTree realTree;
    bool hasRealData = false;
};

// ============================================================================
// CPU BVH 搜索器 (模拟 GPU)
// ============================================================================

class CPUBVHSearcher {
public:
    CPUBVHSearcher(const std::vector<uint8_t>& data) {
        if (data.size() < sizeof(GpuBVHHeader)) return;
        
        header_ = reinterpret_cast<const GpuBVHHeader*>(data.data());
        nodes_ = reinterpret_cast<const GpuBVHNode*>(data.data() + header_->nodeArrayOffset);
        entries_ = reinterpret_cast<const GpuBVHLeafEntry*>(data.data() + header_->entryArrayOffset);
    }
    
    bool isValid() const { return header_ != nullptr && header_->nodeCount > 0; }
    
    // 计算点到边界框的最小距离平方 (7D，包含 offset)
    int64_t boxDistance(const GpuBVHNode& node, const int32_t climate[7]) const {
        int64_t dist = 0;
        
        // 从 uint16 转回 int16 (减去 32768)
        auto getMin = [&](int dim) -> int32_t {
            switch(dim) {
                case 0: return static_cast<int32_t>(node.boxMin0) - 32768;
                case 1: return static_cast<int32_t>(node.boxMin1) - 32768;
                case 2: return static_cast<int32_t>(node.boxMin2) - 32768;
                case 3: return static_cast<int32_t>(node.boxMin3) - 32768;
                case 4: return static_cast<int32_t>(node.boxMin4) - 32768;
                case 5: return static_cast<int32_t>(node.boxMin5) - 32768;
                case 6: return static_cast<int32_t>(node.offsetMin) - 32768;  // offset 维度
                default: return 0;
            }
        };
        
        auto getMax = [&](int dim) -> int32_t {
            switch(dim) {
                case 0: return static_cast<int32_t>(node.boxMax0) - 32768;
                case 1: return static_cast<int32_t>(node.boxMax1) - 32768;
                case 2: return static_cast<int32_t>(node.boxMax2) - 32768;
                case 3: return static_cast<int32_t>(node.boxMax3) - 32768;
                case 4: return static_cast<int32_t>(node.boxMax4) - 32768;
                case 5: return static_cast<int32_t>(node.boxMax5) - 32768;
                default: return 0;
            }
        };
        
        // 前 6 维的距离
        for (int dim = 0; dim < 6; ++dim) {
            int32_t boxMin = getMin(dim);
            int32_t boxMax = getMax(dim);
            int32_t target = climate[dim];
            
            if (target < boxMin) {
                int64_t d = boxMin - target;
                dist += d * d;
            } else if (target > boxMax) {
                int64_t d = target - boxMax;
                dist += d * d;
            }
            // 在范围内，距离为 0
        }
        
        // 第 7 维 (offset): 查询点 offset=0，entry offset>=0
        // 距离下界 = min_offset^2
        int32_t minOffset = getMin(6);
        if (minOffset > 0) {
            dist += static_cast<int64_t>(minOffset) * minOffset;
        }
        
        return dist;
    }
    
    // 计算 entry 的 fitness
    int64_t calcFitness(const int32_t climate[7], uint32_t entryIdx) const {
        const GpuBVHLeafEntry& entry = entries_[entryIdx];
        int64_t fitness = 0;
        
        for (int dim = 0; dim < 6; ++dim) {
            int32_t target = climate[dim];
            int32_t entryMin = entry.paramMin[dim];
            int32_t entryMax = entry.paramMax[dim];
            
            int64_t dist;
            if (target < entryMin) {
                dist = entryMin - target;
            } else if (target > entryMax) {
                dist = target - entryMax;
            } else {
                dist = 0;
            }
            fitness += dist * dist;
        }
        
        // offset 维度
        int64_t offset = entry.paramMin[6];
        fitness += offset * offset;
        
        return fitness;
    }
    
    // BVH 搜索 - 带剪枝和有序遍历
    uint16_t findBiome(const int32_t climate[7]) const {
        if (!isValid()) return 0;
        
        // 栈遍历
        constexpr int MAX_STACK = 64;
        uint32_t stack[MAX_STACK];
        int stackPtr = 0;
        
        stack[stackPtr++] = header_->rootNodeIdx;
        
        uint16_t bestBiome = 0;
        int64_t bestFitness = INT64_MAX;
        
        while (stackPtr > 0) {
            uint32_t nodeIdx = stack[--stackPtr];
            const GpuBVHNode& node = nodes_[nodeIdx];
            
            // 剪枝：如果到边界框的最小距离超过当前最优，跳过
            int64_t boxDist = boxDistance(node, climate);
            if (boxDist >= bestFitness) continue;
            
            if (node.isLeaf()) {
                // 叶节点：遍历 bucket
                uint32_t bucketStart = node.getLeftChildOrBucketStart();
                uint32_t bucketSize = node.getRightChildOrBucketSize();
                
                for (uint32_t i = 0; i < bucketSize; ++i) {
                    uint32_t entryIdx = bucketStart + i;
                    int64_t fit = calcFitness(climate, entryIdx);
                    
                    if (fit < bestFitness) {
                        bestFitness = fit;
                        bestBiome = entries_[entryIdx].biomeId;
                    }
                }
            } else {
                // 内部节点：有序遍历 - 先访问更近的子节点
                uint32_t leftChild = node.getLeftChildOrBucketStart();
                uint32_t rightChild = node.getRightChildOrBucketSize();
                
                int64_t leftDist = boxDistance(nodes_[leftChild], climate);
                int64_t rightDist = boxDistance(nodes_[rightChild], climate);
                
                // 先压入远的，后压入近的（这样近的先弹出）
                if (leftDist <= rightDist) {
                    if (rightDist < bestFitness && stackPtr < MAX_STACK) {
                        stack[stackPtr++] = rightChild;
                    }
                    if (leftDist < bestFitness && stackPtr < MAX_STACK) {
                        stack[stackPtr++] = leftChild;
                    }
                } else {
                    if (leftDist < bestFitness && stackPtr < MAX_STACK) {
                        stack[stackPtr++] = leftChild;
                    }
                    if (rightDist < bestFitness && stackPtr < MAX_STACK) {
                        stack[stackPtr++] = rightChild;
                    }
                }
            }
        }
        
        return bestBiome;
    }
    
private:
    const GpuBVHHeader* header_ = nullptr;
    const GpuBVHNode* nodes_ = nullptr;
    const GpuBVHLeafEntry* entries_ = nullptr;
};

// ============================================================================
// 测试用例
// ============================================================================

TEST_F(BiomeBVHTest, BuildEmpty) {
    BiomeSearchTree empty;
    auto data = BiomeBVHBuilder::build(empty);
    EXPECT_TRUE(data.empty());
}

TEST_F(BiomeBVHTest, BuildSingle) {
    BiomeSearchTree tree;
    BiomeEntry entry;
    entry.biomeId = 42;
    entry.parameters.temperature = {-5000, 5000};
    entry.parameters.humidity = {-5000, 5000};
    tree.entries.push_back(entry);
    
    auto data = BiomeBVHBuilder::build(tree);
    ASSERT_FALSE(data.empty());
    
    auto header = reinterpret_cast<const GpuBVHHeader*>(data.data());
    EXPECT_EQ(header->nodeCount, 1u);
    EXPECT_EQ(header->entryCount, 1u);
}

TEST_F(BiomeBVHTest, BuildRealData) {
    if (!hasRealData) {
        GTEST_SKIP() << "Real biome data not found";
    }
    
    auto data = BiomeBVHBuilder::build(realTree);
    ASSERT_FALSE(data.empty());
    
    auto header = reinterpret_cast<const GpuBVHHeader*>(data.data());
    auto stats = BiomeBVHBuilder::getLastBuildStats();
    
    std::cout << "  Real biome entries: " << realTree.entries.size() << "\n";
    
    // 关键检查：entry 数量不膨胀
    EXPECT_EQ(header->entryCount, realTree.entries.size());
    
    std::cout << "  BVH: " << stats.nodeCount << " nodes, "
              << stats.leafCount << " leaves, depth=" << stats.maxDepth << "\n";
    std::cout << "  Total size: " << stats.totalBytes << " bytes ("
              << stats.totalBytes / 1024.0 << " KB)\n";
    
    // 验证树结构合理
    EXPECT_GT(stats.nodeCount, 0u);
    EXPECT_LE(stats.maxDepth, 20u);
}

TEST_F(BiomeBVHTest, CompareWithBruteForce) {
    if (!hasRealData) {
        GTEST_SKIP() << "Real biome data not found";
    }
    
    // 构建 BVH
    auto bvhData = BiomeBVHBuilder::build(realTree);
    ASSERT_FALSE(bvhData.empty());
    
    CPUBVHSearcher bvhSearcher(bvhData);
    ASSERT_TRUE(bvhSearcher.isValid());
    
    // 生成随机测试点
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int32_t> dist(-10000, 10000);
    
    int totalTests = 1000;
    int matched = 0;
    int mismatched = 0;
    int fitnessMatched = 0;
    
    std::cout << "\n  Comparing BVH with brute-force search...\n";
    
    for (int t = 0; t < totalTests; ++t) {
        ClimateTargetPoint target;
        target.temperature = dist(rng);
        target.humidity = dist(rng);
        target.continentalness = dist(rng);
        target.erosion = dist(rng);
        target.depth = dist(rng);
        target.weirdness = dist(rng);
        
        // 原版暴力搜索
        int64_t bruteFitness;
        uint32_t bruteResult = realTree.findBiomeWithFitness(target, &bruteFitness);
        
        // BVH 搜索
        int32_t climate[7] = {
            static_cast<int32_t>(target.temperature),
            static_cast<int32_t>(target.humidity),
            static_cast<int32_t>(target.continentalness),
            static_cast<int32_t>(target.erosion),
            static_cast<int32_t>(target.depth),
            static_cast<int32_t>(target.weirdness), 0
        };
        uint16_t bvhResult = bvhSearcher.findBiome(climate);
        
        if (bruteResult == bvhResult) {
            matched++;
        } else {
            // 在所有 entries 中查找 BVH 返回的 biome 对应的 entry 和 fitness
            const GpuBVHHeader* header = reinterpret_cast<const GpuBVHHeader*>(bvhData.data());
            const GpuBVHLeafEntry* entries = reinterpret_cast<const GpuBVHLeafEntry*>(
                bvhData.data() + header->entryArrayOffset);
            
            int64_t bvhEntryFitness = INT64_MAX;
            for (uint32_t i = 0; i < header->entryCount; ++i) {
                if (entries[i].biomeId == bvhResult) {
                    int64_t f = bvhSearcher.calcFitness(climate, i);
                    if (f < bvhEntryFitness) {
                        bvhEntryFitness = f;
                    }
                }
            }
            
            // 检查是否 fitness tie
            if (bruteFitness == bvhEntryFitness) {
                fitnessMatched++;
            } else {
                mismatched++;
                if (mismatched <= 5) {
                    std::cerr << "  Mismatch #" << mismatched 
                              << " at (" << target.temperature << "," 
                              << target.humidity << "," << target.continentalness << "):\n";
                    std::cerr << "    Brute: biome=" << bruteResult 
                              << ", fitness=" << bruteFitness << "\n";
                    std::cerr << "    BVH:   biome=" << bvhResult 
                              << ", fitness=" << bvhEntryFitness << "\n";
                }
            }
        }
    }
    
    std::cout << "  Results: " << totalTests << " tests\n";
    std::cout << "    Exact match:   " << matched << " (" 
              << (100.0 * matched / totalTests) << "%)\n";
    std::cout << "    Fitness tie:   " << fitnessMatched << " (" 
              << (100.0 * fitnessMatched / totalTests) << "%)\n";
    std::cout << "    Mismatch:      " << mismatched << " (" 
              << (100.0 * mismatched / totalTests) << "%)\n";
    
    EXPECT_EQ(mismatched, 0) << "BVH search produced incorrect results";
    
    if (mismatched == 0) {
        std::cout << "  ✓ BVH matches brute-force (or has acceptable ties)\n";
    }
}

TEST_F(BiomeBVHTest, SearchPerformance) {
    if (!hasRealData) {
        GTEST_SKIP() << "Real biome data not found";
    }
    
    auto bvhData = BiomeBVHBuilder::build(realTree);
    CPUBVHSearcher bvhSearcher(bvhData);
    
    // 生成测试点
    constexpr int NUM_QUERIES = 10000;
    std::mt19937 rng(54321);
    std::uniform_int_distribution<int32_t> dist(-10000, 10000);
    
    std::vector<ClimateTargetPoint> testPoints(NUM_QUERIES);
    std::vector<std::array<int32_t, 7>> testClimate(NUM_QUERIES);
    
    for (int i = 0; i < NUM_QUERIES; ++i) {
        testPoints[i].temperature = dist(rng);
        testPoints[i].humidity = dist(rng);
        testPoints[i].continentalness = dist(rng);
        testPoints[i].erosion = dist(rng);
        testPoints[i].depth = dist(rng);
        testPoints[i].weirdness = dist(rng);
        
        testClimate[i] = {
            static_cast<int32_t>(testPoints[i].temperature),
            static_cast<int32_t>(testPoints[i].humidity),
            static_cast<int32_t>(testPoints[i].continentalness),
            static_cast<int32_t>(testPoints[i].erosion),
            static_cast<int32_t>(testPoints[i].depth),
            static_cast<int32_t>(testPoints[i].weirdness), 0
        };
    }
    
    // Brute-force
    volatile uint32_t sum1 = 0;
    auto start1 = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < NUM_QUERIES; ++i) {
        sum1 += realTree.findBiome(testPoints[i]);
    }
    auto end1 = std::chrono::high_resolution_clock::now();
    auto bruteTime = std::chrono::duration_cast<std::chrono::microseconds>(end1 - start1);
    
    // BVH
    volatile uint32_t sum2 = 0;
    auto start2 = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < NUM_QUERIES; ++i) {
        sum2 += bvhSearcher.findBiome(testClimate[i].data());
    }
    auto end2 = std::chrono::high_resolution_clock::now();
    auto bvhTime = std::chrono::duration_cast<std::chrono::microseconds>(end2 - start2);
    
    double brutePerQuery = bruteTime.count() / double(NUM_QUERIES);
    double bvhPerQuery = bvhTime.count() / double(NUM_QUERIES);
    double speedup = brutePerQuery / bvhPerQuery;
    
    std::cout << "\n  Search Performance (" << NUM_QUERIES << " queries):\n";
    std::cout << "    Brute-force:  " << bruteTime.count() / 1000.0 << " ms ("
              << brutePerQuery << " µs/query)\n";
    std::cout << "    BVH:          " << bvhTime.count() / 1000.0 << " ms ("
              << bvhPerQuery << " µs/query)\n";
    std::cout << "    Speedup:      " << speedup << "x\n";
    
    // BVH 应该比暴力搜索快
    EXPECT_GT(speedup, 1.0) << "BVH should be faster than brute-force";
}
// ============================================================================
// GPU 测试
// ============================================================================

#ifdef CRUST_USE_VULKAN

#include "gpu/GpuModule.h"
#include "gpu/legacy/BiomeBVHGpuExecutor.h"

class BiomeBVHGpuTest : public BiomeBVHTest {
protected:
    void SetUp() override {
        BiomeBVHTest::SetUp();
        
        // 初始化 GPU
        GpuConfig config;
        config.enableValidation = true;
        config.preferDiscreteGpu = true;
        
        GpuResult result = initializeGpuSystem(config);
        
        if (result != GpuResult::Success) {
            if (result == GpuResult::ErrorVulkanNotAvailable ||
                result == GpuResult::ErrorNoSuitableDevice) {
                m_gpuAvailable = false;
                return;
            }
        }
        m_gpuAvailable = true;
    }
    
    void TearDown() override {
        if (m_gpuAvailable) {
            shutdownGpuSystem();
        }
    }
    
    bool m_gpuAvailable = false;
};

TEST_F(BiomeBVHGpuTest, GpuExecutorInitialize) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    if (!hasRealData) {
        GTEST_SKIP() << "Real biome data not found";
    }
    
    auto bvhData = BiomeBVHBuilder::build(realTree);
    ASSERT_FALSE(bvhData.empty());
    
    BiomeBVHGpuExecutor executor;
    GpuResult result = executor.initialize(bvhData);
    EXPECT_EQ(result, GpuResult::Success);
    
    std::cout << "  GPU executor initialized successfully\n";
    std::cout << "  GLSL shader size: " << executor.getGeneratedGLSL().size() << " bytes\n";
    
    executor.shutdown();
}

TEST_F(BiomeBVHGpuTest, GpuVsCpuCompare) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    if (!hasRealData) {
        GTEST_SKIP() << "Real biome data not found";
    }
    
    // 构建 BVH
    auto bvhData = BiomeBVHBuilder::build(realTree);
    ASSERT_FALSE(bvhData.empty());
    
    // 创建 CPU 搜索器
    CPUBVHSearcher cpuSearcher(bvhData);
    ASSERT_TRUE(cpuSearcher.isValid());
    
    // 创建 GPU 执行器
    BiomeBVHGpuExecutor gpuExecutor;
    ASSERT_EQ(gpuExecutor.initialize(bvhData), GpuResult::Success);
    
    // 生成测试点
    constexpr int NUM_TESTS = 1000;
    std::mt19937 rng(99999);
    std::uniform_int_distribution<int32_t> dist(-10000, 10000);
    
    std::vector<int32_t> climates(NUM_TESTS * 7);
    for (int i = 0; i < NUM_TESTS; ++i) {
        climates[i * 7 + 0] = dist(rng);  // temperature
        climates[i * 7 + 1] = dist(rng);  // humidity
        climates[i * 7 + 2] = dist(rng);  // continentalness
        climates[i * 7 + 3] = dist(rng);  // erosion
        climates[i * 7 + 4] = dist(rng);  // depth
        climates[i * 7 + 5] = dist(rng);  // weirdness
        climates[i * 7 + 6] = 0;          // offset (always 0 for query)
    }
    
    // CPU 搜索
    std::vector<uint16_t> cpuResults(NUM_TESTS);
    for (int i = 0; i < NUM_TESTS; ++i) {
        cpuResults[i] = cpuSearcher.findBiome(&climates[i * 7]);
    }
    
    // GPU 搜索
    std::vector<uint16_t> gpuResults(NUM_TESTS);
    GpuResult result = gpuExecutor.executeBatch(climates.data(), NUM_TESTS, gpuResults.data());
    ASSERT_EQ(result, GpuResult::Success);
    
    // 比较结果
    int matched = 0;
    int mismatched = 0;
    
    for (int i = 0; i < NUM_TESTS; ++i) {
        if (cpuResults[i] == gpuResults[i]) {
            matched++;
        } else {
            mismatched++;
            if (mismatched <= 5) {
                std::cerr << "  GPU/CPU mismatch at #" << i 
                          << ": CPU=" << cpuResults[i] 
                          << ", GPU=" << gpuResults[i] << "\n";
            }
        }
    }
    
    std::cout << "\n  GPU vs CPU comparison (" << NUM_TESTS << " points):\n";
    std::cout << "    Match:    " << matched << " (" 
              << (100.0 * matched / NUM_TESTS) << "%)\n";
    std::cout << "    Mismatch: " << mismatched << " (" 
              << (100.0 * mismatched / NUM_TESTS) << "%)\n";
    
    EXPECT_EQ(mismatched, 0) << "GPU results should match CPU";
    
    gpuExecutor.shutdown();
}

TEST_F(BiomeBVHGpuTest, DumpGLSLShader) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    if (!hasRealData) {
        GTEST_SKIP() << "Real biome data not found";
    }
    
    auto bvhData = BiomeBVHBuilder::build(realTree);
    ASSERT_FALSE(bvhData.empty());
    
    BiomeBVHGpuExecutor executor;
    ASSERT_EQ(executor.initialize(bvhData), GpuResult::Success);
    
    std::cout << "\n========== GENERATED GLSL SHADER ==========\n";
    std::cout << executor.getGeneratedGLSL();
    std::cout << "\n========== END OF GLSL SHADER ==========\n";
    
    executor.shutdown();
}

#endif // CRUST_USE_VULKAN
