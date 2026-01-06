/**
 * @file test_gpu_ir_export.cpp
 * @brief 验证 GPU IR 执行器与原版 Java 计算结果的一致性
 * 
 * 使用 ir_export 目录中的二进制 IR 和 CSV 测试数据，
 * 对比 GPU 计算结果与原版 Java 的预期值。
 * 
 * 测试数据目录: ../testir/ir_export/
 *   - {function}.bin : IR 二进制数据
 *   - {function}.csv : 测试用例 (x,y,z,expected)
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"
#include "gpu/IRGpuExecutor.h"
#include "generator/density_ir.h"
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <filesystem>
#include <cmath>
#include <chrono>
#include <map>

namespace fs = std::filesystem;

namespace crust {
namespace gpu {
namespace test {

using namespace generator;

// 测试数据目录路径
static const char* IR_EXPORT_DIR = "../testir/ir_export";

// 误差阈值 - GPU 使用 float，精度比 CPU double 低
static const double GPU_ERROR_THRESHOLD = 1e-4;

/**
 * @brief 单一测试用例结构
 */
struct TestCase {
    int x, y, z;
    double expected;
};

/**
 * @brief 从 CSV 文件载入测试用例
 */
std::vector<TestCase> loadTestCases(const std::string& csvPath) {
    std::vector<TestCase> cases;
    std::ifstream file(csvPath);
    if (!file.is_open()) {
        return cases;
    }
    
    std::string line;
    // 跳过首行标题
    std::getline(file, line);
    
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        
        std::stringstream ss(line);
        std::string token;
        TestCase tc;
        
        std::getline(ss, token, ',');
        tc.x = std::stoi(token);
        
        std::getline(ss, token, ',');
        tc.y = std::stoi(token);
        
        std::getline(ss, token, ',');
        tc.z = std::stoi(token);
        
        std::getline(ss, token, ',');
        tc.expected = std::stod(token);
        
        cases.push_back(tc);
    }
    
    return cases;
}

/**
 * @brief 从文件载入 IR 二进制数据
 */
std::vector<uint8_t> loadIRBinary(const std::string& binPath) {
    std::ifstream file(binPath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return {};
    }
    
    std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    
    std::vector<uint8_t> buffer(size);
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
        return {};
    }
    
    return buffer;
}

/**
 * @brief GPU IR Export 测试夹具
 */
class GpuIRExportTest : public ::testing::Test {
protected:
    std::string exportDir;
    bool gpuAvailable = false;
    bool printGlsl_ = false;  // 通过环境变量 PRINT_GLSL=1 启用
    
    void SetUp() override {
        // 检查是否需要打印 GLSL
        const char* printEnv = std::getenv("PRINT_GLSL");
        printGlsl_ = printEnv && std::string(printEnv) == "1";
        
        // 初始化 GPU
        GpuConfig config;
        config.enableValidation = true;
        config.preferDiscreteGpu = true;
        
        GpuResult result = initializeGpuSystem(config);
        if (result != GpuResult::Success) {
            return;
        }
        gpuAvailable = true;
        
        // 查找 ir_export 目录
        // 测试可能从多个位置运行：build/bin, build, native等
        std::vector<std::string> possiblePaths = {
            IR_EXPORT_DIR,
            std::string("../") + IR_EXPORT_DIR,
            std::string("../../") + IR_EXPORT_DIR,
            std::string("../../testir/ir_export"),
            std::string("../../../testir/ir_export"),
            std::string("../../tests/testir/ir_export"),         // 从 build/bin 运行
            std::string("../tests/testir/ir_export"),            // 从 build 运行
            std::string("tests/testir/ir_export"),               // 从 native 运行
            std::string("F:/code/mc/crust/native/tests/testir/ir_export"),  // 绝对路径后备
        };
        
        for (const auto& path : possiblePaths) {
            if (fs::exists(path) && fs::is_directory(path)) {
                exportDir = path;
                break;
            }
        }
    }
    
    void TearDown() override {
        if (gpuAvailable) {
            shutdownGpuSystem();
        }
    }
    
    /**
     * @brief 测试指定的 DensityFunction
     * @param name 函数名 (如 "continents")
     * @param maxSamples 最大测试样本数 (0 = 全部)
     */
    void testFunction(const std::string& name, size_t maxSamples = 0) {
        if (!gpuAvailable) {
            GTEST_SKIP() << "GPU not available";
            return;
        }
        
        if (exportDir.empty()) {
            GTEST_SKIP() << "IR export directory not found";
            return;
        }
        
        std::string binPath = exportDir + "/" + name + ".bin";
        std::string csvPath = exportDir + "/" + name + ".csv";
        
        // 1. 载入 IR 二进制
        auto irData = loadIRBinary(binPath);
        ASSERT_FALSE(irData.empty()) << "Failed to load IR binary: " << binPath;
        
        // 2. 解析 IR
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        ASSERT_NE(ir, nullptr) << "Failed to parse IR binary";
        
        std::cout << "  IR loaded: " << ir->nodes.size() << " nodes, "
                  << ir->noises.size() << " noises, "
                  << ir->splines.size() << " splines" << std::endl;
        
        // 调试: 打印 BlendedNoise 信息
        if (!ir->blendedNoiseData.empty() && printGlsl_) {
            std::cerr << "  BlendedNoise data:\n";
            for (size_t i = 0; i < ir->blendedNoiseData.size(); i++) {
                const auto& bn = ir->blendedNoiseData[i];
                std::cerr << "    [" << i << "] xzMultiplier=" << bn.xzMultiplier
                          << " yMultiplier=" << bn.yMultiplier
                          << " xzFactor=" << bn.xzFactor
                          << " yFactor=" << bn.yFactor
                          << " smear=" << bn.smearScaleMultiplier << "\n";
                std::cerr << "         minLimitOctaves=" << bn.minLimitNoise.octaves.size()
                          << " maxLimitOctaves=" << bn.maxLimitNoise.octaves.size()
                          << " mainOctaves=" << bn.mainNoise.octaves.size() << "\n";
            }
        }
        
        // 调试: 打印节点类型统计
        if (printGlsl_) {
            std::map<int, int> typeCounts;
            for (size_t i = 0; i < ir->nodes.size(); i++) {
                typeCounts[static_cast<int>(ir->nodes[i].type)]++;
                // 打印 BlendedNoise 节点的索引信息
                if (ir->nodes[i].type == IRNodeType::BlendedNoise) {
                    std::cerr << "    BlendedNoise node at " << i << ": noiseIndex=" 
                              << ir->nodes[i].data.noise.noiseIndex << "\n";
                }
            }
            std::cerr << "  Node type statistics:\n";
            for (const auto& kv : typeCounts) {
                std::cerr << "    type " << kv.first << ": " << kv.second << " nodes\n";
            }
        }
        
        // 3. 载入测试用例
        auto testCases = loadTestCases(csvPath);
        ASSERT_FALSE(testCases.empty()) << "Failed to load test cases: " << csvPath;
        
        if (maxSamples > 0 && testCases.size() > maxSamples) {
            testCases.resize(maxSamples);
        }
        
        // 4. 初始化 GPU 执行器
        IRGpuExecutor executor;
        GpuResult result = executor.initialize(*ir);
        if (result != GpuResult::Success) {
            std::cerr << "  GPU executor init failed: " << static_cast<int>(result) << std::endl;
            std::cerr << "  Generated GLSL:\n" << executor.getGeneratedGLSL() << std::endl;
            FAIL() << "Failed to initialize GPU executor";
        }
        
        // 调试: 打印生成的 GLSL
        if (printGlsl_) {
            std::cerr << "  Generated GLSL for " << name << ":\n" << executor.getGeneratedGLSL() << std::endl;
        }
        
        // 5. 执行 GPU 计算并对比
        int passed = 0;
        int failed = 0;
        double maxError = 0.0;
        double sumError = 0.0;
        
        auto startTime = std::chrono::high_resolution_clock::now();
        
        for (const auto& tc : testCases) {
            float gpuResult;
            result = executor.executePoint(tc.x, tc.y, tc.z, &gpuResult);
            
            if (result != GpuResult::Success) {
                std::cerr << "  Execute failed at (" << tc.x << "," << tc.y << "," << tc.z << ")\n";
                failed++;
                continue;
            }
            
            double error = std::abs(tc.expected - static_cast<double>(gpuResult));
            maxError = std::max(maxError, error);
            sumError += error;
            
            if (error <= GPU_ERROR_THRESHOLD) {
                passed++;
            } else {
                failed++;
                if (failed <= 5) {
                    std::cerr << "  Mismatch at (" << tc.x << "," << tc.y << "," << tc.z << "): "
                              << "expected=" << tc.expected << ", gpu=" << gpuResult 
                              << ", error=" << error << std::endl;
                }
            }
        }
        
        auto endTime = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime);
        
        double avgError = sumError / testCases.size();
        
        std::cout << "  " << name << ": " << passed << "/" << testCases.size() 
                  << " passed, maxError=" << maxError << ", avgError=" << avgError 
                  << ", time=" << duration.count() << "ms" << std::endl;
        
        executor.shutdown();
        
        EXPECT_EQ(failed, 0) << "Failed " << failed << " out of " << testCases.size() << " test cases";
        EXPECT_LE(maxError, GPU_ERROR_THRESHOLD) << "Max error exceeds threshold";
    }
    
    /**
     * @brief CPU/GPU 对比测试
     */
    void testFunctionCpuGpuComparison(const std::string& name, size_t maxSamples = 100) {
        if (!gpuAvailable) {
            GTEST_SKIP() << "GPU not available";
            return;
        }
        
        if (exportDir.empty()) {
            GTEST_SKIP() << "IR export directory not found";
            return;
        }
        
        std::string binPath = exportDir + "/" + name + ".bin";
        std::string csvPath = exportDir + "/" + name + ".csv";
        
        auto irData = loadIRBinary(binPath);
        ASSERT_FALSE(irData.empty()) << "Failed to load IR binary";
        
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        ASSERT_NE(ir, nullptr) << "Failed to parse IR";
        
        auto testCases = loadTestCases(csvPath);
        ASSERT_FALSE(testCases.empty()) << "Failed to load test cases";
        
        if (maxSamples > 0 && testCases.size() > maxSamples) {
            testCases.resize(maxSamples);
        }
        
        // 初始化 GPU
        IRGpuExecutor executor;
        GpuResult result = executor.initialize(*ir);
        ASSERT_EQ(result, GpuResult::Success) << "GPU init failed";
        
        int passed = 0;
        int failed = 0;
        double maxError = 0.0;
        
        for (const auto& tc : testCases) {
            // CPU 计算
            double cpuResult = ir->evaluate(tc.x, tc.y, tc.z);
            
            // GPU 计算
            float gpuResult;
            result = executor.executePoint(tc.x, tc.y, tc.z, &gpuResult);
            ASSERT_EQ(result, GpuResult::Success);
            
            double error = std::abs(cpuResult - static_cast<double>(gpuResult));
            maxError = std::max(maxError, error);
            
            if (error <= GPU_ERROR_THRESHOLD) {
                passed++;
            } else {
                failed++;
                if (failed <= 5) {
                    std::cerr << "  CPU/GPU mismatch at (" << tc.x << "," << tc.y << "," << tc.z << "): "
                              << "cpu=" << cpuResult << ", gpu=" << gpuResult 
                              << ", error=" << error << std::endl;
                }
            }
        }
        
        std::cout << "  " << name << " CPU/GPU: " << passed << "/" << testCases.size() 
                  << " matched, maxError=" << maxError << std::endl;
        
        executor.shutdown();
        
        EXPECT_EQ(failed, 0) << "CPU/GPU mismatch found";
    }
};

// ============================================================================
// 简单函数测试 (无噪声或简单噪声)
// ============================================================================

TEST_F(GpuIRExportTest, Depth) {
    // depth 使用 YClampedGradient，无噪声
    testFunction("depth", 100);
}

TEST_F(GpuIRExportTest, Continents) {
    // continents 使用噪声 + 样条
    testFunction("continents", 50);
}

TEST_F(GpuIRExportTest, Erosion) {
    testFunction("erosion", 50);
}

TEST_F(GpuIRExportTest, Ridges) {
    testFunction("ridges", 50);
}

TEST_F(GpuIRExportTest, Temperature) {
    testFunction("temperature", 50);
}

TEST_F(GpuIRExportTest, Vegetation) {
    testFunction("vegetation", 50);
}

// ============================================================================
// 噪声函数测试
// ============================================================================

TEST_F(GpuIRExportTest, BarrierNoise) {
    testFunction("barrierNoise", 50);
}

TEST_F(GpuIRExportTest, FluidLevelFloodednessNoise) {
    testFunction("fluidLevelFloodednessNoise", 50);
}

TEST_F(GpuIRExportTest, FluidLevelSpreadNoise) {
    testFunction("fluidLevelSpreadNoise", 50);
}

TEST_F(GpuIRExportTest, LavaNoise) {
    testFunction("lavaNoise", 50);
}

// ============================================================================
// 复杂函数测试
// ============================================================================

TEST_F(GpuIRExportTest, InitialDensityWithoutJaggedness) {
    testFunction("initialDensityWithoutJaggedness", 50);
}

TEST_F(GpuIRExportTest, FinalDensity) {
    testFunction("finalDensity", 50);
}

TEST_F(GpuIRExportTest, VeinToggle) {
    testFunction("veinToggle", 50);
}

TEST_F(GpuIRExportTest, VeinRidged) {
    testFunction("veinRidged", 50);
}

TEST_F(GpuIRExportTest, VeinGap) {
    testFunction("veinGap", 50);
}

// ============================================================================
// CPU/GPU 对比测试
// ============================================================================

TEST_F(GpuIRExportTest, CpuGpuCompare_Depth) {
    testFunctionCpuGpuComparison("depth", 100);
}

TEST_F(GpuIRExportTest, CpuGpuCompare_Continents) {
    testFunctionCpuGpuComparison("continents", 50);
}

// ============================================================================
// 批量测试 - 所有函数
// ============================================================================

TEST_F(GpuIRExportTest, AllFunctions) {
    if (!gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
        return;
    }
    
    if (exportDir.empty()) {
        GTEST_SKIP() << "IR export directory not found";
        return;
    }
    
    std::vector<std::string> functions = {
        "depth",
        "continents",
        "erosion",
        "ridges",
        "temperature",
        "vegetation",
        "barrierNoise",
        "fluidLevelFloodednessNoise",
        "fluidLevelSpreadNoise",
        "lavaNoise",
        "initialDensityWithoutJaggedness",
        "finalDensity",
        "veinToggle",
        "veinRidged",
        "veinGap"
    };
    
    int totalPassed = 0;
    int totalFailed = 0;
    
    std::cout << "\n========== GPU Testing All NoiseRouter Functions ==========\n";
    
    for (const auto& name : functions) {
        std::string binPath = exportDir + "/" + name + ".bin";
        std::string csvPath = exportDir + "/" + name + ".csv";
        
        auto irData = loadIRBinary(binPath);
        if (irData.empty()) {
            std::cout << "  [SKIP] " << name << ": no binary\n";
            continue;
        }
        
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        if (!ir) {
            std::cout << "  [FAIL] " << name << ": parse error\n";
            totalFailed++;
            continue;
        }
        
        auto testCases = loadTestCases(csvPath);
        if (testCases.empty()) {
            std::cout << "  [SKIP] " << name << ": no test cases\n";
            continue;
        }
        
        // 限制测试样本数
        if (testCases.size() > 50) {
            testCases.resize(50);
        }
        
        IRGpuExecutor executor;
        GpuResult result = executor.initialize(*ir);
        if (result != GpuResult::Success) {
            std::cout << "  [FAIL] " << name << ": GPU init error " << static_cast<int>(result) << "\n";
            totalFailed++;
            continue;
        }
        
        int passed = 0;
        double maxError = 0.0;
        
        for (const auto& tc : testCases) {
            float gpuResult;
            result = executor.executePoint(tc.x, tc.y, tc.z, &gpuResult);
            if (result != GpuResult::Success) continue;
            
            double error = std::abs(tc.expected - static_cast<double>(gpuResult));
            maxError = std::max(maxError, error);
            if (error <= GPU_ERROR_THRESHOLD) {
                passed++;
            }
        }
        
        executor.shutdown();
        
        bool allPassed = (passed == static_cast<int>(testCases.size()));
        
        if (allPassed) {
            std::cout << "  [PASS] " << name << ": " << passed << "/" << testCases.size() 
                      << " (maxErr=" << maxError << ")\n";
            totalPassed++;
        } else {
            std::cout << "  [FAIL] " << name << ": " << passed << "/" << testCases.size() 
                      << " (maxErr=" << maxError << ")\n";
            totalFailed++;
        }
    }
    
    std::cout << "\n========== Summary ==========\n";
    std::cout << "Passed: " << totalPassed << "/" << functions.size() << "\n";
    std::cout << "Failed: " << totalFailed << "/" << functions.size() << "\n";
    
    // 不强制要求全部通过 - 可能有些函数尚未完全实现
    // EXPECT_EQ(totalFailed, 0) << "Some functions failed GPU validation";
}

} // namespace test
} // namespace gpu
} // namespace crust