/**
 * @file test_density_ir_export.cpp
 * @brief 验证 DensityIR 与原版 Java 之计算，以证其一致性
 * 
 * 以游戏所导出之 IR 二进制及 CSV 测试数据为凭，验证之。
 * 无须启动游戏，独立运行可也。
 * 
 * 测试数据目录: ir_export/
 *   - {function}.bin : IR 二进制数据
 *   - {function}.csv : 测试用例 (x,y,z,expected)
 *   - metadata.json  : 元数据
 */

#include <gtest/gtest.h>
#include "generator/density_ir.h"
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <filesystem>
#include <cmath>

namespace fs = std::filesystem;
using namespace crust::generator;

// 测试数据目录路径（相对于测试执行目录）
static const char* IR_EXPORT_DIR = "ir_export";

// 许可之误差阈值
static const double ERROR_THRESHOLD = 1e-10;

/**
 * @brief 单一测试用例之结构
 */
struct TestCase {
    int x, y, z;
    double expected;
};

/**
 * @brief 自 CSV 文件中载入测试用例
 */
std::vector<TestCase> loadTestCases(const std::string& csvPath) {
    std::vector<TestCase> cases;
    std::ifstream file(csvPath);
    if (!file.is_open()) {
        return cases;
    }
    
    std::string line;
    // 略过首行标题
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
 * @brief 自文件载入 IR 二进制数据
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
 * @brief 验证单一 DensityFunction 之 C++ IR 实现
 */
class DensityIRExportTest : public ::testing::Test {
protected:
    std::string exportDir;
    
    void SetUp() override {
        // 尝试多种可能路径
        std::vector<std::string> possiblePaths = {
            IR_EXPORT_DIR,
            std::string("../") + IR_EXPORT_DIR,
            std::string("../../") + IR_EXPORT_DIR,
            std::string("testir/") + IR_EXPORT_DIR,
        };
        
        for (const auto& path : possiblePaths) {
            if (fs::exists(path) && fs::is_directory(path)) {
                exportDir = path;
                break;
            }
        }
    }
    
    /**
     * @brief 验证指定之函数
     */
    void testFunction(const std::string& name) {
        if (exportDir.empty()) {
            GTEST_SKIP() << "IR export directory not found";
            return;
        }
        
        std::string binPath = exportDir + "/" + name + ".bin";
        std::string csvPath = exportDir + "/" + name + ".csv";
        
        // 载入 IR 二进制
        auto irData = loadIRBinary(binPath);
        ASSERT_FALSE(irData.empty()) << "Failed to load IR binary: " << binPath;
        
        // 解析 IR
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        ASSERT_NE(ir, nullptr) << "Failed to parse IR binary";
        
        // 载入测试用例
        auto testCases = loadTestCases(csvPath);
        ASSERT_FALSE(testCases.empty()) << "Failed to load test cases: " << csvPath;
        
        // 执行测试
        int passed = 0;
        int failed = 0;
        double maxError = 0.0;
        double sumError = 0.0;

        for (const auto& tc : testCases) {
            // 计算 C++ IR 之值
            double cppResult = ir->evaluate(tc.x, tc.y, tc.z);
            
            // 计算误差
            double error = std::abs(tc.expected - cppResult);
            maxError = std::max(maxError, error);
            sumError += error;
            
            if (error <= ERROR_THRESHOLD) {
                passed++;
            } else {
                failed++;
                // 输出前数项不匹配之处
                if (failed <= 5) {
                    std::cerr << "  Mismatch at (" << tc.x << "," << tc.y << "," << tc.z << "): "
                              << "expected=" << tc.expected << ", cpp=" << cppResult 
                              << ", error=" << error << std::endl;
                }
            }
        }
        
        double avgError = sumError / testCases.size();
        
        std::cout << "  " << name << ": " << passed << "/" << testCases.size() 
                  << " passed, maxError=" << maxError << ", avgError=" << avgError << std::endl;
        
        // 断言全部通过
        EXPECT_EQ(failed, 0) << "Failed " << failed << " out of " << testCases.size() << " test cases";
        EXPECT_LE(maxError, ERROR_THRESHOLD) << "Max error exceeds threshold";
    }
};

// ============================================================================
// 个别测试 - 每 NoiseRouter 函数一测
// ============================================================================

TEST_F(DensityIRExportTest, BarrierNoise) {
    testFunction("barrierNoise");
}

TEST_F(DensityIRExportTest, FluidLevelFloodednessNoise) {
    testFunction("fluidLevelFloodednessNoise");
}

TEST_F(DensityIRExportTest, FluidLevelSpreadNoise) {
    testFunction("fluidLevelSpreadNoise");
}

TEST_F(DensityIRExportTest, LavaNoise) {
    testFunction("lavaNoise");
}

TEST_F(DensityIRExportTest, Temperature) {
    testFunction("temperature");
}

TEST_F(DensityIRExportTest, Vegetation) {
    testFunction("vegetation");
}

TEST_F(DensityIRExportTest, Continents) {
    testFunction("continents");
}

TEST_F(DensityIRExportTest, Erosion) {
    testFunction("erosion");
}

TEST_F(DensityIRExportTest, Depth) {
    testFunction("depth");
}

TEST_F(DensityIRExportTest, Ridges) {
    testFunction("ridges");
}

TEST_F(DensityIRExportTest, InitialDensityWithoutJaggedness) {
    testFunction("initialDensityWithoutJaggedness");
}

TEST_F(DensityIRExportTest, FinalDensity) {
    testFunction("finalDensity");
}

TEST_F(DensityIRExportTest, VeinToggle) {
    testFunction("veinToggle");
}

TEST_F(DensityIRExportTest, VeinRidged) {
    testFunction("veinRidged");
}

TEST_F(DensityIRExportTest, VeinGap) {
    testFunction("veinGap");
}

// ============================================================================
// 批量测试 - 一次验证所有函数
// ============================================================================

TEST_F(DensityIRExportTest, AllFunctions) {
    if (exportDir.empty()) {
        GTEST_SKIP() << "IR export directory not found";
        return;
    }
    
    std::vector<std::string> functions = {
        "barrierNoise",
        "fluidLevelFloodednessNoise",
        "fluidLevelSpreadNoise",
        "lavaNoise",
        "temperature",
        "vegetation",
        "continents",
        "erosion",
        "depth",
        "ridges",
        "initialDensityWithoutJaggedness",
        "finalDensity",
        "veinToggle",
        "veinRidged",
        "veinGap"
    };
    
    int totalPassed = 0;
    int totalFailed = 0;
    
    std::cout << "\n========== Testing All NoiseRouter Functions ==========\n";
    
    for (const auto& name : functions) {
        std::string binPath = exportDir + "/" + name + ".bin";
        std::string csvPath = exportDir + "/" + name + ".csv";
        
        auto irData = loadIRBinary(binPath);
        if (irData.empty()) {
            std::cerr << "  " << name << ": SKIP (no binary)\n";
            continue;
        }
        
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        if (!ir) {
            std::cerr << "  " << name << ": FAIL (parse error)\n";
            totalFailed++;
            continue;
        }
        
        auto testCases = loadTestCases(csvPath);
        if (testCases.empty()) {
            std::cerr << "  " << name << ": SKIP (no test cases)\n";
            continue;
        }
        
        int passed = 0;
        double maxError = 0.0;
        
        for (const auto& tc : testCases) {
            double cppResult = ir->evaluate(tc.x, tc.y, tc.z);
            double error = std::abs(tc.expected - cppResult);
            maxError = std::max(maxError, error);
            if (error <= ERROR_THRESHOLD) {
                passed++;
            }
        }
        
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
    
    EXPECT_EQ(totalFailed, 0) << "Some functions failed validation";
}
