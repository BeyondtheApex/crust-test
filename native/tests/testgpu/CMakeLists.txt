cmake_minimum_required(VERSION 3.15)
project(crust_gpu_tests VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ============================================================================
# 多线程编译配置
# ============================================================================
if(MSVC)
    # Visual Studio 使用 /MP 开启多核编译
    add_compile_options(/MP)
    message(STATUS "Enabled multi-processor compilation (/MP)")
endif()

# ============================================================================
# Vulkan SDK 检测 (仅当作为独立项目构建时)
# ============================================================================
if(NOT Vulkan_FOUND)
    if(NOT DEFINED ENV{VULKAN_SDK})
        # 尝试常见位置
        set(VULKAN_SEARCH_PATHS
            "D:/VulkanSDK"
            "C:/VulkanSDK"
            "$ENV{USERPROFILE}/VulkanSDK"
        )
        foreach(SEARCH_PATH ${VULKAN_SEARCH_PATHS})
            if(EXISTS "${SEARCH_PATH}")
                file(GLOB VULKAN_VERSIONS "${SEARCH_PATH}/1.*")
                if(VULKAN_VERSIONS)
                    list(SORT VULKAN_VERSIONS ORDER DESCENDING)
                    list(GET VULKAN_VERSIONS 0 LATEST_VERSION)
                    set(ENV{VULKAN_SDK} "${LATEST_VERSION}")
                    set(Vulkan_INCLUDE_DIR "${LATEST_VERSION}/Include")
                    set(Vulkan_LIBRARY "${LATEST_VERSION}/Lib/vulkan-1.lib")
                    message(STATUS "Found Vulkan SDK at: ${LATEST_VERSION}")
                    break()
                endif()
            endif()
        endforeach()
    endif()

    find_package(Vulkan REQUIRED)
    if(NOT Vulkan_FOUND)
        message(FATAL_ERROR "Vulkan SDK not found. GPU tests require Vulkan SDK.")
    endif()
endif()

# ============================================================================
# Google Test 测试框架
# ============================================================================
include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# ============================================================================
# 头文件目录
# ============================================================================
# 使用 CMAKE_CURRENT_SOURCE_DIR 以支持作为子目录构建
set(NATIVE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
include_directories(${NATIVE_ROOT}/include)
include_directories(${Vulkan_INCLUDE_DIRS})

# ============================================================================
# 第三方库 (仅当作为独立项目构建时添加)
# ============================================================================
if(NOT TARGET volk)
    # VOLK
    set(VOLK_STATIC_DEFINES ON CACHE BOOL "")
    set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "")
    set(VOLK_INSTALL OFF CACHE BOOL "")
    add_subdirectory(${NATIVE_ROOT}/third_party/volk ${CMAKE_BINARY_DIR}/volk)
    target_include_directories(volk PUBLIC ${Vulkan_INCLUDE_DIRS})
endif()

if(NOT TARGET VulkanMemoryAllocator)
    # VMA
    set(VMA_STATIC_VULKAN_FUNCTIONS OFF CACHE BOOL "")
    set(VMA_DYNAMIC_VULKAN_FUNCTIONS ON CACHE BOOL "")
    add_subdirectory(${NATIVE_ROOT}/third_party/vma ${CMAKE_BINARY_DIR}/vma)
    target_include_directories(VulkanMemoryAllocator INTERFACE ${Vulkan_INCLUDE_DIRS})
endif()

if(NOT TARGET glm)
    # GLM
    set(GLM_ENABLE_CXX_20 ON CACHE BOOL "")
    set(GLM_BUILD_TESTS OFF CACHE BOOL "")
    add_subdirectory(${NATIVE_ROOT}/third_party/glm ${CMAKE_BINARY_DIR}/glm)
endif()

# ============================================================================
# GPU 模块源文件
# ============================================================================
set(GPU_SOURCES
    ${NATIVE_ROOT}/src/gpu/VmaImpl.cpp
    ${NATIVE_ROOT}/src/gpu/VulkanCore.cpp
    ${NATIVE_ROOT}/src/gpu/ResourceSystem.cpp
    ${NATIVE_ROOT}/src/gpu/PipelineSystem.cpp
    ${NATIVE_ROOT}/src/gpu/ComputeEngine.cpp
    ${NATIVE_ROOT}/src/gpu/SyncBridge.cpp
    ${NATIVE_ROOT}/src/gpu/ir_compiler.cpp
    ${NATIVE_ROOT}/src/gpu/ir_compiler_visitors.cpp
    ${NATIVE_ROOT}/src/gpu/ir_plugin.cpp
    ${NATIVE_ROOT}/src/gpu/sampling_config.cpp
    ${NATIVE_ROOT}/src/gpu/gpu_data_packer.cpp
    ${NATIVE_ROOT}/src/gpu/IRGpuExecutor.cpp
    ${NATIVE_ROOT}/src/gpu/PerlinSimplexGpuExecutor.cpp
    ${NATIVE_ROOT}/src/gpu/SectionGpuExecutor.cpp
    ${NATIVE_ROOT}/src/gpu/SectionBatchQueue.cpp
    ${NATIVE_ROOT}/src/gpu/GpuCache2DPool.cpp
    ${NATIVE_ROOT}/src/gpu/GpuGeneratorContext.cpp
    ${NATIVE_ROOT}/src/gpu/CompletionTracker.cpp
    ${NATIVE_ROOT}/src/gpu/RingBufferManager.cpp
    ${NATIVE_ROOT}/src/gpu/biome_bvh.cpp
    ${NATIVE_ROOT}/src/gpu/BiomeBVHGpuExecutor.cpp
    ${NATIVE_ROOT}/src/gpu/VerticalExistenceGpuExecutor.cpp
    ${NATIVE_ROOT}/src/gpu/GpuRegionCache2DPool.cpp
    ${NATIVE_ROOT}/src/gpu/SectionSchedulingHelper.cpp
    ${NATIVE_ROOT}/src/Logger.cpp
    ${NATIVE_ROOT}/src/generator/density_ir.cpp
)

# ============================================================================
# 测试源文件
# ============================================================================
set(TEST_SOURCES
    test_gpu_init.cpp
    test_ir_compiler.cpp
    test_ir_gpu_executor.cpp
    test_gpu_ir_export.cpp
    test_biome_bvh.cpp
    test_vertical_existence.cpp
    test_section_gpu_executor.cpp
)

# ============================================================================
# 创建测试可执行文件
# ============================================================================
add_executable(gpu_tests 
    ${GPU_SOURCES}
    ${TEST_SOURCES}
)

# 编译定义
target_compile_definitions(gpu_tests PRIVATE
    CRUST_USE_VULKAN
    CRUST_HAS_VULKAN_HPP
)

# 链接库
target_link_libraries(gpu_tests 
    GTest::gtest
    GTest::gtest_main
    volk
    VulkanMemoryAllocator
    glm
)

# 链接 mimalloc（如果父项目启用了 CRUST_USE_MIMALLOC）
if(TARGET mimalloc-static)
    target_link_libraries(gpu_tests mimalloc-static)
    target_compile_definitions(gpu_tests PRIVATE CRUST_USE_MIMALLOC)
    message(STATUS "gpu_tests: Linking with mimalloc")
endif()

# Shaderc
find_library(SHADERC_LIB shaderc_combined 
    PATHS "$ENV{VULKAN_SDK}/Lib"
)
if(SHADERC_LIB)
    target_link_libraries(gpu_tests ${SHADERC_LIB})
    target_compile_definitions(gpu_tests PRIVATE CRUST_HAS_SHADERC)
endif()

# ============================================================================
# 设置输出目录
# ============================================================================
set_target_properties(gpu_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
)

# ============================================================================
# CTest 集成
# ============================================================================
enable_testing()
include(GoogleTest)
gtest_discover_tests(gpu_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
