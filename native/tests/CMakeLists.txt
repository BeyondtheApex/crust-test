# ============================================================================
# Crust Native Tests
# ============================================================================
cmake_minimum_required(VERSION 3.15)

enable_testing()

# ============================================================================
# 测试子目录
# ============================================================================

# DensityIR 测试
add_subdirectory(testir)

# 并行光照测试
add_subdirectory(test_parallel_light)

# GPU worldgen validation metadata runner. The initial assertion layers do not
# need a Vulkan device, so keep the automation target available in all test builds.
add_subdirectory(gpu_validation)

# GPU 模块测试 (需要 Vulkan SDK)
if(USE_VULKAN AND Vulkan_FOUND)
    add_subdirectory(testgpu)
    message(STATUS "GPU tests enabled")
endif()

# 注意: old/ 目录中的测试已过时，不再包含
# 如需测试旧功能，请参考 old/ 中的代码重新编写现代化测试

