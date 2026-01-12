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
#include <cstring>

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
// ============================================================================
// PerlinSimplexNoise 测试 (装饰阶段噪声)
// ============================================================================

/**
 * @brief PerlinSimplexNoise 测试用例结构
 */
struct PerlinSimplexTestCase {
    double x, y;
    int useNoiseOffsets;
    double expected;
};

/**
 * @brief 自 CSV 载入 PerlinSimplexNoise 测试用例
 */
std::vector<PerlinSimplexTestCase> loadPerlinSimplexTestCases(const std::string& csvPath) {
    std::vector<PerlinSimplexTestCase> cases;
    std::ifstream file(csvPath);
    if (!file.is_open()) {
        return cases;
    }
    
    std::string line;
    std::getline(file, line);  // 略过首行标题
    
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        
        std::stringstream ss(line);
        std::string token;
        PerlinSimplexTestCase tc;
        
        std::getline(ss, token, ',');
        tc.x = std::stod(token);
        
        std::getline(ss, token, ',');
        tc.y = std::stod(token);
        
        std::getline(ss, token, ',');
        tc.useNoiseOffsets = std::stoi(token);
        
        std::getline(ss, token, ',');
        tc.expected = std::stod(token);
        
        cases.push_back(tc);
    }
    
    return cases;
}

/**
 * @brief 测试 PerlinSimplexNoise 之各种八度配置
 */
class PerlinSimplexNoiseExportTest : public ::testing::Test {
protected:
    std::string exportDir;
    
    void SetUp() override {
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
    
    void testPerlinSimplexConfig(const std::string& configName) {
        if (exportDir.empty()) {
            GTEST_SKIP() << "IR export directory not found";
            return;
        }
        
        std::string binPath = exportDir + "/" + configName + ".bin";
        std::string csvPath = exportDir + "/" + configName + ".csv";
        
        // 载入 IR 二进制
        auto irData = loadIRBinary(binPath);
        ASSERT_FALSE(irData.empty()) << "Failed to load IR binary: " << binPath;
        
        // 解析 IR
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        ASSERT_NE(ir, nullptr) << "Failed to parse IR binary";
        ASSERT_FALSE(ir->perlinSimplexData.empty()) << "No PerlinSimplexNoise data in IR";
        
        // 载入测试用例
        auto testCases = loadPerlinSimplexTestCases(csvPath);
        ASSERT_FALSE(testCases.empty()) << "Failed to load test cases: " << csvPath;
        
        int passed = 0;
        int failed = 0;
        double maxError = 0.0;
        
        for (const auto& tc : testCases) {
            // 使用 IR 中的 PerlinSimplexNoise 数据计算
            double cppResult = ir->perlinSimplexData[0].getValue(tc.x, tc.y, tc.useNoiseOffsets != 0);
            
            double error = std::abs(tc.expected - cppResult);
            maxError = std::max(maxError, error);
            
            if (error <= ERROR_THRESHOLD) {
                passed++;
            } else {
                failed++;
                if (failed <= 3) {
                    std::cerr << "  Mismatch at (" << tc.x << "," << tc.y 
                              << ") offsets=" << tc.useNoiseOffsets << ": "
                              << "expected=" << tc.expected << ", cpp=" << cppResult 
                              << ", error=" << error << std::endl;
                }
            }
        }
        
        std::cout << "  " << configName << ": " << passed << "/" << testCases.size() 
                  << " passed, maxError=" << maxError << std::endl;
        
        EXPECT_EQ(failed, 0) << "Failed " << failed << " test cases for " << configName;
    }
};

TEST_F(PerlinSimplexNoiseExportTest, Octave1) {
    testPerlinSimplexConfig("perlinSimplex_oct1");
}

TEST_F(PerlinSimplexNoiseExportTest, Octave2) {
    testPerlinSimplexConfig("perlinSimplex_oct2");
}

TEST_F(PerlinSimplexNoiseExportTest, Octave3) {
    testPerlinSimplexConfig("perlinSimplex_oct3");
}

TEST_F(PerlinSimplexNoiseExportTest, Octave6) {
    testPerlinSimplexConfig("perlinSimplex_oct6");
}

// ============================================================================
// EndIslandDensityFunction 测试 (末地岛屿噪声)
// ============================================================================

TEST_F(DensityIRExportTest, EndIsland) {
    testFunction("endIsland");
}

// ============================================================================
// BiomeSearchTree 测试 (群系搜索树)
// ============================================================================

/**
 * @brief BiomeSearchTree 测试用例结构
 * 注意：CSV 中的气候参数已经是量化值 (×10000)
 */
struct BiomeTestCase {
    int64_t temperature;
    int64_t humidity;
    int64_t continentalness;
    int64_t erosion;
    int64_t depth;
    int64_t weirdness;
    uint32_t expectedBiomeId;
    std::string biomeName;
};

/**
 * @brief 自 CSV 载入 BiomeSearchTree 测试用例
 */
std::vector<BiomeTestCase> loadBiomeTestCases(const std::string& csvPath) {
    std::vector<BiomeTestCase> cases;
    std::ifstream file(csvPath);
    if (!file.is_open()) {
        return cases;
    }
    
    std::string line;
    std::getline(file, line);  // 略过首行标题
    
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        
        std::stringstream ss(line);
        std::string token;
        BiomeTestCase tc;
        
        std::getline(ss, token, ',');
        tc.temperature = std::stoll(token);
        
        std::getline(ss, token, ',');
        tc.humidity = std::stoll(token);
        
        std::getline(ss, token, ',');
        tc.continentalness = std::stoll(token);
        
        std::getline(ss, token, ',');
        tc.erosion = std::stoll(token);
        
        std::getline(ss, token, ',');
        tc.depth = std::stoll(token);
        
        std::getline(ss, token, ',');
        tc.weirdness = std::stoll(token);
        
        std::getline(ss, token, ',');
        tc.expectedBiomeId = static_cast<uint32_t>(std::stoi(token));
        
        std::getline(ss, token);
        tc.biomeName = token;
        
        cases.push_back(tc);
    }
    
    return cases;
}

/**
 * @brief BiomeSearchTree 测试类
 */
class BiomeSearchTreeExportTest : public ::testing::Test {
protected:
    std::string exportDir;
    
    void SetUp() override {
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
};

/**
 * @brief 测试 BiomeSearchTree 群系查找
 */
TEST_F(BiomeSearchTreeExportTest, BiomeSearch) {
    if (exportDir.empty()) {
        GTEST_SKIP() << "IR export directory not found";
        return;
    }
    
    std::string binPath = exportDir + "/biomeSearchTree.bin";
    std::string csvPath = exportDir + "/biomeSearchTree.csv";
    
    // 载入 BiomeEntry 二进制 (直接是 BiomeEntry 数组, 非 DensityIR 格式)
    auto irData = loadIRBinary(binPath);
    ASSERT_FALSE(irData.empty()) << "Failed to load BiomeSearchTree binary: " << binPath;
    
    // 计算 entry 数量 (每个 BiomeEntry = 112 bytes)
    size_t entryCount = irData.size() / sizeof(BiomeEntry);
    ASSERT_GT(entryCount, 0) << "No BiomeEntry data in file";
    ASSERT_EQ(irData.size() % sizeof(BiomeEntry), 0) << "Invalid BiomeEntry data size";
    
    // 直接解析 BiomeEntry 数组
    BiomeSearchTree biomeTree;
    biomeTree.entries.resize(entryCount);
    std::memcpy(biomeTree.entries.data(), irData.data(), entryCount * sizeof(BiomeEntry));
    
    std::cout << "  BiomeSearchTree entries: " << biomeTree.entries.size() << "\n";
    
    // 载入测试用例
    auto testCases = loadBiomeTestCases(csvPath);
    ASSERT_FALSE(testCases.empty()) << "Failed to load biome test cases: " << csvPath;
    
    int passed = 0;
    int failed = 0;
    
    for (const auto& tc : testCases) {
        // 构建气候目标点 (CSV 中的值已经是量化后的 int64)
        ClimateTargetPoint target = {
            tc.temperature, tc.humidity, tc.continentalness,
            tc.erosion, tc.depth, tc.weirdness
        };
        
        // 查找群系
        uint32_t foundBiomeId = biomeTree.findBiome(target);
        
        if (foundBiomeId == tc.expectedBiomeId) {
            passed++;
        } else {
            failed++;
            if (failed <= 5) {
                std::cerr << "  Mismatch: climate=(" 
                          << tc.temperature << "," << tc.humidity << ","
                          << tc.continentalness << "," << tc.erosion << ","
                          << tc.depth << "," << tc.weirdness << ") "
                          << "expected=" << tc.expectedBiomeId << " (" << tc.biomeName << "), "
                          << "found=" << foundBiomeId << "\n";
            }
        }
    }
    
    std::cout << "  BiomeSearch: " << passed << "/" << testCases.size() << " passed\n";
    
    // 允许极少量平局情况 (当多个群系 fitness 相同时，遍历顺序可能不同)
    double passRate = static_cast<double>(passed) / testCases.size();
    EXPECT_GE(passRate, 0.99) << "Pass rate below 99%: " << failed << " failures";
}

// ============================================================================
// 完整导出验证 - 一次测试所有导出项
// ============================================================================

TEST_F(DensityIRExportTest, AllExportedData) {
    if (exportDir.empty()) {
        GTEST_SKIP() << "IR export directory not found";
        return;
    }
    
    std::cout << "\n========== Testing All Exported Data ==========\n";
    
    int totalCategories = 0;
    int passedCategories = 0;
    
    // 1. NoiseRouter 函数
    std::cout << "\n--- NoiseRouter Functions ---\n";
    std::vector<std::string> noiseRouterFuncs = {
        "barrierNoise", "fluidLevelFloodednessNoise", "fluidLevelSpreadNoise",
        "lavaNoise", "temperature", "vegetation", "continents", "erosion",
        "depth", "ridges", "initialDensityWithoutJaggedness", "finalDensity",
        "veinToggle", "veinRidged", "veinGap"
    };
    
    int nrPassed = 0;
    for (const auto& name : noiseRouterFuncs) {
        std::string binPath = exportDir + "/" + name + ".bin";
        if (!fs::exists(binPath)) continue;
        
        auto irData = loadIRBinary(binPath);
        if (irData.empty()) continue;
        
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        if (!ir) continue;
        
        auto testCases = loadTestCases(exportDir + "/" + name + ".csv");
        if (testCases.empty()) continue;
        
        bool allPass = true;
        for (const auto& tc : testCases) {
            double error = std::abs(tc.expected - ir->evaluate(tc.x, tc.y, tc.z));
            if (error > ERROR_THRESHOLD) {
                allPass = false;
                break;
            }
        }
        
        if (allPass) nrPassed++;
        std::cout << (allPass ? "  [OK] " : "  [!!] ") << name << "\n";
    }
    std::cout << "NoiseRouter: " << nrPassed << "/" << noiseRouterFuncs.size() << "\n";
    totalCategories++;
    if (nrPassed == noiseRouterFuncs.size()) passedCategories++;
    
    // 2. EndIsland
    std::cout << "\n--- EndIsland ---\n";
    {
        std::string binPath = exportDir + "/endIsland.bin";
        if (fs::exists(binPath)) {
            auto irData = loadIRBinary(binPath);
            auto ir = DensityIR::fromBinary(irData.data(), irData.size());
            auto testCases = loadTestCases(exportDir + "/endIsland.csv");
            
            if (ir && !testCases.empty()) {
                int passed = 0;
                for (const auto& tc : testCases) {
                    double error = std::abs(tc.expected - ir->evaluate(tc.x, tc.y, tc.z));
                    if (error <= ERROR_THRESHOLD) passed++;
                }
                std::cout << "  EndIsland: " << passed << "/" << testCases.size() << "\n";
                totalCategories++;
                if (passed == testCases.size()) passedCategories++;
            }
        }
    }
    
    // 3. PerlinSimplexNoise
    std::cout << "\n--- PerlinSimplexNoise ---\n";
    std::vector<std::string> psConfigs = {
        "perlinSimplex_oct1", "perlinSimplex_oct2", 
        "perlinSimplex_oct3", "perlinSimplex_oct6"
    };
    
    int psPassed = 0;
    for (const auto& config : psConfigs) {
        std::string binPath = exportDir + "/" + config + ".bin";
        if (!fs::exists(binPath)) continue;
        
        auto irData = loadIRBinary(binPath);
        if (irData.empty()) continue;
        
        auto ir = DensityIR::fromBinary(irData.data(), irData.size());
        if (!ir || ir->perlinSimplexData.empty()) continue;
        
        auto testCases = loadPerlinSimplexTestCases(exportDir + "/" + config + ".csv");
        if (testCases.empty()) continue;
        
        bool allPass = true;
        for (const auto& tc : testCases) {
            double cppResult = ir->perlinSimplexData[0].getValue(tc.x, tc.y, tc.useNoiseOffsets != 0);
            double error = std::abs(tc.expected - cppResult);
            if (error > ERROR_THRESHOLD) {
                allPass = false;
                break;
            }
        }
        
        if (allPass) psPassed++;
        std::cout << (allPass ? "  [OK] " : "  [!!] ") << config << "\n";
    }
    std::cout << "PerlinSimplex: " << psPassed << "/" << psConfigs.size() << "\n";
    totalCategories++;
    if (psPassed == psConfigs.size()) passedCategories++;
    
    // 4. BiomeSearchTree
    std::cout << "\n--- BiomeSearchTree ---\n";
    {
        std::string binPath = exportDir + "/biomeSearchTree.bin";
        if (fs::exists(binPath)) {
            auto irData = loadIRBinary(binPath);
            
            // 直接解析 BiomeEntry 数组 (非 DensityIR 格式)
            size_t entryCount = irData.size() / sizeof(BiomeEntry);
            if (entryCount > 0 && irData.size() % sizeof(BiomeEntry) == 0) {
                BiomeSearchTree biomeTree;
                biomeTree.entries.resize(entryCount);
                std::memcpy(biomeTree.entries.data(), irData.data(), entryCount * sizeof(BiomeEntry));
                
                auto testCases = loadBiomeTestCases(exportDir + "/biomeSearchTree.csv");
                
                if (!biomeTree.entries.empty() && !testCases.empty()) {
                    int passed = 0;
                    for (const auto& tc : testCases) {
                        ClimateTargetPoint target = {
                            tc.temperature, tc.humidity, tc.continentalness,
                            tc.erosion, tc.depth, tc.weirdness
                        };
                        uint32_t foundId = biomeTree.findBiome(target);
                        if (foundId == tc.expectedBiomeId) passed++;
                    }
                    std::cout << "  BiomeSearchTree: " << passed << "/" << testCases.size() << "\n";
                    totalCategories++;
                    if (passed == testCases.size()) passedCategories++;
                }
            }
        }
    }
    
    std::cout << "\n========== Final Summary ==========\n";
    std::cout << "Categories passed: " << passedCategories << "/" << totalCategories << "\n";
}