# ============================================================================
# DensityIR 测试 (链接 crust_core OBJECT 库)
# ============================================================================
# 本测试直接链接主项目的 crust_core OBJECT 库
# 需要通过父项目构建：cd native && cmake -B build -DBUILD_TESTS=ON && cmake --build build
# ============================================================================
cmake_minimum_required(VERSION 3.15)

# ============================================================================
# Google Test 测试框架 (应该已由父项目提供)
# ============================================================================
if(NOT TARGET GTest::gtest)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.14.0
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

# ============================================================================
# 测试源文件
# ============================================================================
set(TEST_SOURCES
    test_density_ir_export.cpp
)

# ============================================================================
# 创建测试可执行文件
# ============================================================================
add_executable(density_ir_tests ${TEST_SOURCES})

# 链接 crust_core OBJECT 库和依赖
target_link_libraries(density_ir_tests 
    $<TARGET_OBJECTS:crust_core>
    crust_deps
    GTest::gtest
    GTest::gtest_main
)

# 继承 crust_core 的编译设置
target_include_directories(density_ir_tests PRIVATE
    $<TARGET_PROPERTY:crust_core,INCLUDE_DIRECTORIES>
)
target_compile_definitions(density_ir_tests PRIVATE
    $<TARGET_PROPERTY:crust_core,COMPILE_DEFINITIONS>
)

# ============================================================================
# 设置输出目录
# ============================================================================
set_target_properties(density_ir_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
)

# ============================================================================
# 复制测试数据至输出目录
# ============================================================================
add_custom_command(TARGET density_ir_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/ir_export"
        "${CMAKE_BINARY_DIR}/bin/ir_export"
    COMMENT "Copying IR export test data..."
)

# ============================================================================
# CTest 集成
# ============================================================================
enable_testing()
add_test(NAME density_ir_tests COMMAND density_ir_tests)
