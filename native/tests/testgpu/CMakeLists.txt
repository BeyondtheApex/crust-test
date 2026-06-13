# ============================================================================
# GPU 测试 (链接 crust_core OBJECT 库)
# ============================================================================
# 本测试链接主项目的 crust_core OBJECT 库，不再重复编译源文件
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
# GPU gtest 只保留 WorldGenerator 端到端入口。其余过时 GPU gtest
# 由 gpu_validation 和 GUI/验证程序取代，不再编译进默认测试目标。
set(TEST_SOURCES
    test_world_generator.cpp
)

# ============================================================================
# 创建测试可执行文件
# ============================================================================
add_executable(gpu_tests ${TEST_SOURCES})

# 链接 crust_core OBJECT 库和依赖
target_link_libraries(gpu_tests PRIVATE
    crust_core
    crust_deps
    GTest::gtest
    GTest::gtest_main
)

# MSVC expands object-library dependencies into an explicit .obj list for this
# test target. Link the generated object-library archive as well so newly added
# objects are available without duplicating source compilation in tests.
target_link_options(gpu_tests PRIVATE
    "$<$<CXX_COMPILER_ID:MSVC>:${CMAKE_BINARY_DIR}/crust_core.dir/$<CONFIG>/crust_core.lib>"
)

# 继承 crust_core 的编译设置
target_include_directories(gpu_tests PRIVATE
    $<TARGET_PROPERTY:crust_core,INCLUDE_DIRECTORIES>
)
target_compile_definitions(gpu_tests PRIVATE
    $<TARGET_PROPERTY:crust_core,COMPILE_DEFINITIONS>
)

# ============================================================================
# 设置输出目录
# ============================================================================
set_target_properties(gpu_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
)

# ============================================================================
# 复制测试数据
# ============================================================================
add_custom_command(TARGET gpu_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/tests/testir/ir_export"
        "${CMAKE_BINARY_DIR}/bin/ir_export"
    COMMENT "Copying IR export test data..."
)

# ============================================================================
# CTest 集成
# ============================================================================
enable_testing()
add_test(NAME gpu_tests COMMAND gpu_tests)

