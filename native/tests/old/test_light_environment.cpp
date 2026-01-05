/**
 * test_light_environment.cpp - 光照环境测试
 * 
 * 使用导出的 .crust3 区域文件和 .crustregistry 注册表
 * 测试光照系统的正确性。
 */

#include <gtest/gtest.h>
#include "TestRegionLoader.h"
#include <filesystem>
#include <iostream>

namespace crust {
namespace test {

// ============================================================================
// 测试配置
// ============================================================================

// 测试数据路径 (相对于测试运行目录)
static const char* TEST_REGION_PATH = "../../run/crust_dumps/test1.crust3";
static const char* TEST_REGISTRY_PATH = "../../run/crust_dumps/block_registry.crustregistry";

// ============================================================================
// 测试固件
// ============================================================================

class LightEnvironmentTest : public ::testing::Test {
protected:
    static TestLightEnvironment env;
    static bool setupDone;
    
    static void SetUpTestSuite() {
        if (setupDone) return;
        
        // 尝试多个可能的路径
        std::vector<std::string> regionPaths = {
            TEST_REGION_PATH,
            "../../../run/crust_dumps/test1.crust3",
            "F:/code/mc/crust/run/crust_dumps/test1.crust3"
        };
        
        std::vector<std::string> registryPaths = {
            TEST_REGISTRY_PATH,
            "../../../run/crust_dumps/block_registry.crustregistry",
            "F:/code/mc/crust/run/crust_dumps/block_registry.crustregistry"
        };
        
        std::string foundRegion, foundRegistry;
        
        for (const auto& path : regionPaths) {
            if (std::filesystem::exists(path)) {
                foundRegion = path;
                break;
            }
        }
        
        for (const auto& path : registryPaths) {
            if (std::filesystem::exists(path)) {
                foundRegistry = path;
                break;
            }
        }
        
        if (foundRegion.empty()) {
            std::cout << "Warning: Test region file not found, some tests will be skipped\n";
            return;
        }
        
        if (foundRegistry.empty()) {
            std::cout << "Warning: Registry file not found, light source detection disabled\n";
        }
        
        std::cout << "Loading test environment:\n";
        std::cout << "  Region: " << foundRegion << "\n";
        std::cout << "  Registry: " << foundRegistry << "\n";
        
        if (env.setup(foundRegion, foundRegistry)) {
            setupDone = true;
            std::cout << "  Loaded " << env.loader.getChunkCount() << " chunks\n";
            std::cout << "  Total sections: " << env.loader.getTotalSections() << "\n";
            std::cout << "  Light sources: " << env.loader.getTotalLightSources() << "\n";
        } else {
            std::cout << "  Failed to load test environment\n";
        }
    }
};

TestLightEnvironment LightEnvironmentTest::env;
bool LightEnvironmentTest::setupDone = false;

// ============================================================================
// 基础测试 - 数据加载
// ============================================================================

TEST_F(LightEnvironmentTest, RegionLoaded) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    EXPECT_TRUE(env.loader.isRegionLoaded());
    EXPECT_GT(env.loader.getChunkCount(), 0);
}

TEST_F(LightEnvironmentTest, RegistryLoaded) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    EXPECT_TRUE(env.loader.isRegistryLoaded());
    
    // 应该有一些光源类型
    int lightSourceTypes = env.loader.getRegistry().countLightSources();
    std::cout << "  Light source block types: " << lightSourceTypes << "\n";
    EXPECT_GT(lightSourceTypes, 0);
}

TEST_F(LightEnvironmentTest, ChunksHaveSections) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    for (const auto& chunk : env.loader.getChunks()) {
        EXPECT_FALSE(chunk.sections.empty()) 
            << "Chunk (" << chunk.chunkX << ", " << chunk.chunkZ << ") has no sections";
    }
}

// ============================================================================
// 光源测试
// ============================================================================

TEST_F(LightEnvironmentTest, FindLightSources) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    auto sources = env.findAllLightSources();
    std::cout << "  Found " << sources.size() << " light source blocks\n";
    
    // 打印一些光源信息
    int printed = 0;
    for (const auto& src : sources) {
        if (printed++ < 10) {
            std::cout << "    Chunk(" << src.cx << "," << src.cz << ") "
                      << "pos(" << src.x << "," << src.y << "," << src.z << ") "
                      << "blockId=" << src.blockId << " emission=" << src.emission << "\n";
        }
    }
    if (sources.size() > 10) {
        std::cout << "    ... and " << (sources.size() - 10) << " more\n";
    }
}

TEST_F(LightEnvironmentTest, LightSourcesHaveBlockLight) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    auto sources = env.findAllLightSources();
    
    int sourcesWithLight = 0;
    int sourcesWithoutLight = 0;
    
    for (const auto& src : sources) {
        int blockLight = env.getBlockLight(src.cx, src.cz, src.x, src.y, src.z);
        if (blockLight > 0) {
            sourcesWithLight++;
        } else {
            sourcesWithoutLight++;
            if (sourcesWithoutLight <= 5) {
                std::cout << "  Warning: Light source at (" << src.cx << "," << src.cz << ") "
                          << "pos(" << src.x << "," << src.y << "," << src.z << ") "
                          << "has no block light (blockId=" << src.blockId << ")\n";
            }
        }
    }
    
    std::cout << "  Sources with block light: " << sourcesWithLight << "\n";
    std::cout << "  Sources without block light: " << sourcesWithoutLight << "\n";
    
    // 大多数光源应该有光
    if (!sources.empty()) {
        double ratio = static_cast<double>(sourcesWithLight) / sources.size();
        EXPECT_GT(ratio, 0.5) << "Less than 50% of light sources have block light";
    }
}

// ============================================================================
// Section 光照统计
// ============================================================================

TEST_F(LightEnvironmentTest, SectionLightStatistics) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    int sectionsWithBlocks = 0;
    int sectionsWithBlockLight = 0;
    int sectionsWithSkyLight = 0;
    int sectionsWithLightSources = 0;
    
    for (const auto& chunk : env.loader.getChunks()) {
        for (const auto& section : chunk.sections) {
            int nonEmpty = section.countNonEmpty();
            int withBlockLight = section.countBlocksWithBlockLight();
            int withSkyLight = section.countBlocksWithSkyLight();
            int lightSources = section.countLightSources(env.loader.getRegistry());
            
            if (nonEmpty > 0) sectionsWithBlocks++;
            if (withBlockLight > 0) sectionsWithBlockLight++;
            if (withSkyLight > 0) sectionsWithSkyLight++;
            if (lightSources > 0) sectionsWithLightSources++;
        }
    }
    
    std::cout << "  Sections with blocks: " << sectionsWithBlocks << "\n";
    std::cout << "  Sections with block light: " << sectionsWithBlockLight << "\n";
    std::cout << "  Sections with sky light: " << sectionsWithSkyLight << "\n";
    std::cout << "  Sections with light sources: " << sectionsWithLightSources << "\n";
}

// ============================================================================
// 详细光照分析
// ============================================================================

TEST_F(LightEnvironmentTest, DetailedSectionAnalysis) {
    if (!setupDone) GTEST_SKIP() << "Test data not available";
    
    std::cout << "\n=== Detailed Section Analysis ===\n";
    
    for (const auto& chunk : env.loader.getChunks()) {
        bool hasInterestingData = false;
        
        for (const auto& section : chunk.sections) {
            int nonEmpty = section.countNonEmpty();
            int lightSources = section.countLightSources(env.loader.getRegistry());
            int withBlockLight = section.countBlocksWithBlockLight();
            
            // 只报告有方块的 section
            if (nonEmpty > 0) {
                if (!hasInterestingData) {
                    std::cout << "\nChunk (" << chunk.chunkX << ", " << chunk.chunkZ << "):\n";
                    hasInterestingData = true;
                }
                
                std::cout << "  Section Y=" << static_cast<int>(section.sectionY) 
                          << ": " << nonEmpty << " blocks";
                
                if (lightSources > 0) {
                    std::cout << ", " << lightSources << " light sources";
                }
                
                std::cout << "\n";
                std::cout << "    Block Light: " << withBlockLight << " blocks lit\n";
                std::cout << "    Sky Light:   " << section.countBlocksWithSkyLight() << " blocks lit\n";
            }
        }
    }
}

} // namespace test
} // namespace crust