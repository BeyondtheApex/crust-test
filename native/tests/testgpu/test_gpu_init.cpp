/**
 * @file test_gpu_init.cpp
 * @brief GPU 模块初始化测试
 * 
 * 测试 GPU 模块的基本功能：
 * - VulkanCore 初始化
 * - 设备选择
 * - 资源系统初始化
 * - 简单的缓冲区创建
 */

#include <gtest/gtest.h>

// 必须在包含 GPU 头文件之前定义
#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"

namespace crust {
namespace gpu {
namespace test {

// ============================================================================
// 测试夹具
// ============================================================================

class GpuInitTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 每个测试前不初始化，让测试自己控制
    }
    
    void TearDown() override {
        // 确保关闭 GPU 系统
        shutdownGpuSystem();
    }
};

// ============================================================================
// 基本初始化测试
// ============================================================================

TEST_F(GpuInitTest, CheckVulkanAvailability) {
    // 测试：检查 Vulkan 是否可用
    // 这个测试不会失败，只是报告可用性
    
    GpuConfig config;
    config.enableValidation = true;
    config.preferDiscreteGpu = true;
    
    GpuResult result = initializeGpuSystem(config);
    
    if (result == GpuResult::Success) {
        std::cout << "✓ Vulkan 可用，GPU 系统初始化成功" << std::endl;
        EXPECT_TRUE(isGpuAvailable());
    } else if (result == GpuResult::ErrorVulkanNotAvailable) {
        std::cout << "✗ Vulkan 运行时不可用" << std::endl;
        GTEST_SKIP() << "Vulkan not available on this system";
    } else if (result == GpuResult::ErrorNoSuitableDevice) {
        std::cout << "✗ 没有找到合适的 GPU" << std::endl;
        GTEST_SKIP() << "No suitable GPU found";
    } else {
        std::cout << "✗ GPU 初始化失败: " << static_cast<int>(result) << std::endl;
        FAIL() << "Unexpected initialization error: " << static_cast<int>(result);
    }
}

TEST_F(GpuInitTest, InitializeWithValidation) {
    // 测试：启用验证层初始化
    
    GpuConfig config;
    config.enableValidation = true;
    
    GpuResult result = initializeGpuSystem(config);
    
    if (result != GpuResult::Success) {
        if (result == GpuResult::ErrorVulkanNotAvailable ||
            result == GpuResult::ErrorNoSuitableDevice) {
            GTEST_SKIP() << "GPU not available";
        }
        FAIL() << "Initialization failed: " << static_cast<int>(result);
    }
    
    // 验证核心已初始化
    EXPECT_TRUE(VulkanCore::instance().isInitialized());
    
    // 获取设备能力
    auto& core = VulkanCore::instance();
    const auto& caps = core.getDeviceCapabilities();
    
    std::cout << "设备名称: " << caps.deviceName << std::endl;
    std::cout << "显存大小: " << (caps.totalDeviceMemory / 1024 / 1024) << " MB" << std::endl;
    std::cout << "Subgroup 大小: " << caps.subgroupSize << std::endl;
    std::cout << "Timeline Semaphore: " << (caps.supportsTimelineSemaphores ? "是" : "否") << std::endl;
}

TEST_F(GpuInitTest, InitializeWithoutValidation) {
    // 测试：禁用验证层初始化（生产模式）
    
    GpuConfig config;
    config.enableValidation = false;
    
    GpuResult result = initializeGpuSystem(config);
    
    if (result != GpuResult::Success) {
        if (result == GpuResult::ErrorVulkanNotAvailable ||
            result == GpuResult::ErrorNoSuitableDevice) {
            GTEST_SKIP() << "GPU not available";
        }
        FAIL() << "Initialization failed: " << static_cast<int>(result);
    }
    
    EXPECT_TRUE(isGpuAvailable());
}

TEST_F(GpuInitTest, DoubleInitialization) {
    // 测试：重复初始化应该安全地返回 Success
    
    GpuConfig config;
    config.enableValidation = false;
    
    GpuResult result1 = initializeGpuSystem(config);
    if (result1 != GpuResult::Success) {
        if (result1 == GpuResult::ErrorVulkanNotAvailable ||
            result1 == GpuResult::ErrorNoSuitableDevice) {
            GTEST_SKIP() << "GPU not available";
        }
    }
    
    // 再次初始化
    GpuResult result2 = initializeGpuSystem(config);
    EXPECT_EQ(result2, GpuResult::Success);
}

TEST_F(GpuInitTest, ShutdownWithoutInit) {
    // 测试：未初始化时关闭不应该崩溃
    shutdownGpuSystem();
    EXPECT_FALSE(isGpuAvailable());
}

// ============================================================================
// 资源系统测试
// ============================================================================

class ResourceSystemTest : public ::testing::Test {
protected:
    void SetUp() override {
        GpuConfig config;
        config.enableValidation = true;
        
        GpuResult result = initializeGpuSystem(config);
        if (result != GpuResult::Success) {
            GTEST_SKIP() << "GPU not available";
        }
    }
    
    void TearDown() override {
        shutdownGpuSystem();
    }
};

// ============================================================================
// VMA 内存分配测试
// ============================================================================

TEST_F(ResourceSystemTest, CreateDeviceBuffer) {
    // 测试：创建设备本地缓冲区
    auto& resourceSystem = ResourceSystem::instance();
    
    const size_t bufferSize = 1024 * 1024; // 1MB
    GpuBuffer buffer;
    
    GpuResult result = resourceSystem.createBuffer(
        bufferSize,
        BufferUsage::StorageBuffer,
        &buffer
    );
    
    EXPECT_EQ(result, GpuResult::Success);
    EXPECT_NE(buffer.buffer, VK_NULL_HANDLE);
    EXPECT_NE(buffer.allocation, VK_NULL_HANDLE);
    EXPECT_GE(buffer.size, bufferSize);
    
    std::cout << "✓ 设备缓冲区创建成功: " << bufferSize << " 字节" << std::endl;
    
    // 清理
    resourceSystem.destroyBuffer(buffer);
}

TEST_F(ResourceSystemTest, CreateStagingBuffer) {
    // 测试：创建 Staging 缓冲区 (CPU 可访问)
    auto& resourceSystem = ResourceSystem::instance();
    
    const size_t bufferSize = 64 * 1024; // 64KB
    GpuBuffer buffer;
    
    // 使用 HostVisible 标志创建 CPU 可访问缓冲区
    GpuResult result = resourceSystem.createBuffer(
        bufferSize,
        BufferUsage::TransferSrc | BufferUsage::HostVisible,
        &buffer
    );
    
    EXPECT_EQ(result, GpuResult::Success);
    EXPECT_NE(buffer.buffer, VK_NULL_HANDLE);
    
    std::cout << "✓ Staging 缓冲区创建成功: " << bufferSize << " 字节" << std::endl;
    
    // 清理
    resourceSystem.destroyBuffer(buffer);
}

TEST_F(ResourceSystemTest, CreateMultipleBuffers) {
    // 测试：创建多个缓冲区并验证内存分配
    auto& resourceSystem = ResourceSystem::instance();
    
    const int numBuffers = 10;
    const size_t bufferSize = 256 * 1024; // 256KB 每个
    std::vector<GpuBuffer> buffers(numBuffers);
    
    for (int i = 0; i < numBuffers; ++i) {
        GpuResult result = resourceSystem.createBuffer(
            bufferSize,
            BufferUsage::StorageBuffer,
            &buffers[i]
        );
        EXPECT_EQ(result, GpuResult::Success);
    }
    
    std::cout << "✓ 批量创建 " << numBuffers << " 个缓冲区成功，总计: " 
              << (numBuffers * bufferSize / 1024) << " KB" << std::endl;
    
    // 清理
    for (auto& buffer : buffers) {
        resourceSystem.destroyBuffer(buffer);
    }
}

// ============================================================================
// Shader 编译测试
// ============================================================================

class ShaderCompileTest : public ::testing::Test {
protected:
    void SetUp() override {
        GpuConfig config;
        config.enableValidation = true;
        
        GpuResult result = initializeGpuSystem(config);
        if (result != GpuResult::Success) {
            GTEST_SKIP() << "GPU not available";
        }
    }
    
    void TearDown() override {
        shutdownGpuSystem();
    }
};

TEST_F(ShaderCompileTest, CompileSimpleComputeShader) {
    // 测试：编译简单的 Compute Shader
    auto& pipelineSystem = PipelineSystem::instance();
    ShaderCompiler& compiler = pipelineSystem.getShaderCompiler();
    
    // 简单的 Compute Shader - 每个线程写入一个值
    const char* shaderSource = R"(
#version 450
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) buffer OutputBuffer {
    float data[];
} output_buffer;

void main() {
    uint idx = gl_GlobalInvocationID.x;
    output_buffer.data[idx] = float(idx) * 0.5;
}
)";
    
    ShaderCompileResult compileResult = compiler.compile(
        shaderSource,
        ShaderType::Compute,
        "main"
    );
    
    EXPECT_TRUE(compileResult.success);
    EXPECT_GT(compileResult.spirvCode.size(), 0u);
    
    if (compileResult.success) {
        std::cout << "✓ 简单 Compute Shader 编译成功: " 
                  << compileResult.spirvCode.size() * 4 << " 字节 SPIR-V" << std::endl;
    } else {
        std::cout << "✗ 编译失败: " << compileResult.errorMessage << std::endl;
    }
}

TEST_F(ShaderCompileTest, CompileDensityShader) {
    // 测试：编译密度计算 Shader (模拟地形生成)
    auto& pipelineSystem = PipelineSystem::instance();
    ShaderCompiler& compiler = pipelineSystem.getShaderCompiler();
    
    const char* shaderSource = R"(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 8) in;

// 密度输出
layout(set = 0, binding = 0) buffer DensityBuffer {
    float density[];
} densityOut;

// Push constants
layout(push_constant) uniform PushConstants {
    int sectionX;
    int sectionY;
    int sectionZ;
    int seed;
} pc;

// 简单的 3D 噪声函数模拟
float noise3D(vec3 p) {
    return fract(sin(dot(p, vec3(12.9898, 78.233, 45.164))) * 43758.5453);
}

void main() {
    uvec3 localPos = gl_LocalInvocationID;
    uvec3 globalPos = uvec3(pc.sectionX, pc.sectionY, pc.sectionZ) * 16u + localPos;
    
    // 3D 位置
    vec3 worldPos = vec3(globalPos);
    
    // 简单的密度函数：Y 轴衰减 + 噪声
    float baseDensity = 64.0 - worldPos.y;
    float noiseValue = noise3D(worldPos * 0.1) * 16.0;
    float density = baseDensity + noiseValue;
    
    // 写入输出
    uint index = localPos.x + localPos.y * 16u + localPos.z * 256u;
    densityOut.density[index] = density;
}
)";
    
    ShaderCompileResult compileResult = compiler.compile(
        shaderSource,
        ShaderType::Compute,
        "main"
    );
    
    EXPECT_TRUE(compileResult.success);
    EXPECT_GT(compileResult.spirvCode.size(), 0u);
    
    if (compileResult.success) {
        std::cout << "✓ 密度计算 Shader 编译成功: " 
                  << compileResult.spirvCode.size() * 4 << " 字节 SPIR-V" << std::endl;
    } else {
        std::cout << "✗ 编译失败: " << compileResult.errorMessage << std::endl;
    }
}

TEST_F(ShaderCompileTest, CompileWithSyntaxError) {
    // 测试：带语法错误的 Shader 应该返回编译失败
    auto& pipelineSystem = PipelineSystem::instance();
    ShaderCompiler& compiler = pipelineSystem.getShaderCompiler();
    
    const char* shaderSource = R"(
#version 450
layout(local_size_x = 64) in;

void main() {
    // 故意的语法错误：缺少分号
    float x = 1.0
    float y = 2.0;
}
)";
    
    ShaderCompileResult compileResult = compiler.compile(
        shaderSource,
        ShaderType::Compute,
        "main"
    );
    
    EXPECT_FALSE(compileResult.success);
    EXPECT_EQ(compileResult.spirvCode.size(), 0u);
    
    std::cout << "✓ 语法错误检测正确：编译失败" << std::endl;
    if (!compileResult.errorMessage.empty()) {
        std::cout << "  错误信息: " << compileResult.errorMessage.substr(0, 100) << "..." << std::endl;
    }
}

// ============================================================================
// Pipeline 创建测试
// ============================================================================

TEST_F(ShaderCompileTest, CreateShaderModule) {
    // 测试：创建 Shader Module
    auto& pipelineSystem = PipelineSystem::instance();
    ShaderCompiler& compiler = pipelineSystem.getShaderCompiler();
    
    const char* shaderSource = R"(
#version 450
layout(local_size_x = 64) in;

layout(set = 0, binding = 0) buffer Data {
    float values[];
} data;

void main() {
    uint idx = gl_GlobalInvocationID.x;
    data.values[idx] *= 2.0;
}
)";
    
    ShaderCompileResult compileResult = compiler.compile(
        shaderSource,
        ShaderType::Compute,
        "main"
    );
    ASSERT_TRUE(compileResult.success);
    
    // 创建 Shader Module
    VkShaderModule shaderModule = VK_NULL_HANDLE;
    GpuResult moduleResult = compiler.createShaderModule(
        compileResult.spirvCode,
        &shaderModule
    );
    
    EXPECT_EQ(moduleResult, GpuResult::Success);
    EXPECT_NE(shaderModule, VK_NULL_HANDLE);
    
    std::cout << "✓ Shader Module 创建成功" << std::endl;
    
    // 清理
    if (shaderModule != VK_NULL_HANDLE) {
        compiler.destroyShaderModule(shaderModule);
    }
}

} // namespace test
} // namespace gpu
} // namespace crust

// ============================================================================
// 主函数
// ============================================================================

#ifdef _WIN32
#include <windows.h>
#endif

int main(int argc, char** argv) {
    // Windows 下设置控制台为 UTF-8 编码
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
    
    ::testing::InitGoogleTest(&argc, argv);
    
    std::cout << "========================================" << std::endl;
    std::cout << "       Crust GPU 模块测试" << std::endl;
    std::cout << "========================================" << std::endl;
    
    return RUN_ALL_TESTS();
}
