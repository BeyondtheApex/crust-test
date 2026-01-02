cmake_minimum_required(VERSION 3.15)
project(crust_tests VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 获取 Google Test
include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
)
# Windows: 防止覆盖父项目的编译器/链接器设置
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# 头文件目录
include_directories(${CMAKE_SOURCE_DIR}/../include)

# 定义 CRUST_EXPORTS 以便 API 函数可以编译
add_definitions(-DCRUST_EXPORTS)

# 定义 CRUST_ENABLE_AUTO_CONSTRUCT 启用对象池自动构造（仅测试环境需要）
add_definitions(-DCRUST_ENABLE_AUTO_CONSTRUCT)

# 定义压缩库宏
add_definitions(-DCRUST_USE_LZ4)
add_definitions(-DCRUST_USE_LZ4_HC)
add_definitions(-DCRUST_USE_ZSTD)

# Crust 源文件 (直接编译，不链接 DLL)
set(CRUST_SOURCES
    # Logger 模块
    ../src/Logger.cpp
    
    ../src/section/Section.cpp
    # ../src/section/Palette.cpp  # 已废弃，移至 deprecated/
    # ../src/memory/MemoryPool.cpp  # 已移除
    ../src/memory/GlobalPools.cpp
    ../src/memory/GlobalStats.cpp
    # ../src/memory/GlobalComplexDataStore.cpp  # 已废弃，移至 deprecated/
    # ../src/memory/SectionAllocator.cpp  # 已删除，直接使用 SectionDataPool
    ../src/memory/SectionComplexData.cpp
    # ../src/memory/SectionDataPool.cpp  # 已废弃，移至 deprecated/，使用 FixedObjectPool 模板实现
    # ../src/memory/ChunkColumnPool.cpp  # 已迁移到头文件，使用 FixedObjectPool 实现
    ../src/memory/SectionStructureData.cpp
    ../src/memory/UnifiedComplexDataStore.cpp
    ../src/memory/UnifiedComplexData.cpp
    ../src/memory/OverflowPool.cpp
    ../src/scheduler/TickScheduler.cpp
    ../src/memory/SectionEntityData.cpp
    ../src/memory/SectionTickData.cpp
    # ../src/memory/SectionPool.cpp  # 已迁移到头文件
    ../src/memory/ContainerStorage.cpp
    # ../src/spatial/SectionIndex.cpp  # 已移除，功能内联到World
    # ../src/sync/DirtyTracker.cpp  # 已废弃
    # ../src/sync/TypedDirtyTracker.cpp  # 已废弃，使用 GlobalDirtyTracker
    ../src/sync/GlobalDirtyTracker.cpp
    ../src/world/World.cpp
    ../src/world/ChunkColumn.cpp
    ../src/lighting/LightEngine.cpp
    ../src/generator/ChunkGenerator.cpp
    ../src/io/CrustRegionMmapIO.cpp
    ../src/io/CrustRegionCompressedIO.cpp
    # V4 LMDB 存储
    ../src/io/CrustLMDB.cpp
    ../src/io/CrustRegionV4.cpp
    ../src/io/CrustRegionManagerV4.cpp
    # IO 网络编解码模块
    ../src/io/VarInt.cpp
    ../src/io/BitStorage.cpp
    ../src/io/NetworkPalette.cpp
    # ../src/io/SectionCodec.cpp  # 已废弃，移至 deprecated/io/
    # ../src/io/LightCodec.cpp    # 已废弃，移至 deprecated/io/
    ../src/io/NetworkCodec.cpp
    ../src/io/SectionDirectCodec.cpp
    ../src/BlockStateRegistry.cpp
    ../src/api/api_world.cpp
    ../src/api/api_block.cpp
    ../src/api/api_section.cpp
    ../src/api/api_handle.cpp
    ../src/api/api_misc.cpp
    ../src/api/api_generator.cpp
    ../src/api/api_section_data.cpp
    ../src/api/api_blockentity.cpp
    ../src/api/api_lighting.cpp
    ../src/api/api_region_io.cpp
    ../src/api/api_region_manager_v4.cpp  # V4 RegionManager API
    ../src/memory/SWMRNibbleArray.cpp
)

# 测试源文件
set(TEST_SOURCES
    # test_section.cpp  # 包含已删除API的测试 (Light, Clone, ContentHash)
    test_section_counters.cpp
    test_section_lod.cpp
    test_section_lod_enhanced.cpp  # LOD增强测试
    test_section_data.cpp  # SectionData 和 GlobalComplexDataStore 测试
    test_section_complex_data.cpp  # BlockEntity 复杂数据存储测试
    test_section_biome.cpp  # Biome 数据存储测试
    test_block_entity_extended.cpp  # BlockEntity 扩展测试 (scratchpad/边界/卸载)
    test_game_flow_simulation.cpp   # 游戏完整流程模拟测试
    test_global_pools.cpp
    test_global_stats.cpp  # 全局统计测试
    # test_palette.cpp  # Palette 已废弃，移至 deprecated/
    # test_memory_pool.cpp  # MemoryPool已移除
    # test_section_index.cpp  # SectionIndex已移除
    test_world.cpp
    # test_stress.cpp  # 使用MemoryPool (旧版)
    test_stress_enhanced.cpp  # 新增强压力测试
    test_api.cpp
    test_generator.cpp
    test_block_state_registry.cpp  # BlockStateRegistry 和增量更新测试
    test_chunk_column.cpp  # ChunkColumn 测试
    test_heightmap.cpp  # 高度图测试 (Jump-Scan Algorithm)
    test_lighting.cpp  # 光照系统测试 (BFS Propagation)
    # test_lighting_multi_removal.cpp  # 多光源移除场景测试
    test_logger.cpp  # 日志系统测试
    test_swmr_nibble_array.cpp  # SWMRNibbleArray 单写多读数组测试
    test_chunk_column_memory.cpp
    # test_section_data_pool.cpp  # SectionDataPool 对象池性能测试 (已禁用：不符合实际使用规范，应通过 Section::inflate() 使用)
    # test_typed_dirty_tracker.cpp  # TypedDirtyTracker 类型化脏标记测试
    # test_crust_region.cpp  # v1 Region Format 测试已删除，使用 v2 mmap 格式
    test_crust_region_mmap.cpp  # v2 mmap Region Format 测试
    test_crust_region_compressed.cpp  # v3 压缩 Region Format 测试
    test_region_manager_v4.cpp  # v4 LMDB Region Format 测试
    test_light_environment.cpp  # 光照环境测试 (使用导出的 .crust3 文件)
    # test_light_removal_from_dump.cpp  # 光照移除测试 (模拟游戏流程)
    test_network_codec.cpp  # 网络编解码测试 (VarInt, BitStorage, Palette, Section, Light)
    test_client_server_codec.cpp  # 客户端-服务端网络编解码测试
    TestRegionLoader.cpp  # 测试用区域加载器
    main.cpp
)

# 创建测试可执行文件
add_executable(crust_tests ${CRUST_SOURCES} ${TEST_SOURCES})

# 链接 Google Test
target_link_libraries(crust_tests PRIVATE GTest::gtest GTest::gtest_main)

# 链接 LZ4
target_link_libraries(crust_tests PRIVATE lz4)
target_include_directories(crust_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party/lz4)

# 链接 ZSTD
target_link_libraries(crust_tests PRIVATE zstd)
target_include_directories(crust_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)

# 链接 LMDB
target_link_libraries(crust_tests PRIVATE lmdb)
target_include_directories(crust_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party/lmdb)

# 添加 ankerl::unordered_dense (header-only)
target_include_directories(crust_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party)

# 链接 mimalloc（如果父项目启用了）
if(TARGET mimalloc-static)
    target_link_libraries(crust_tests PRIVATE mimalloc-static)
    target_include_directories(crust_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party/mimalloc/include)
endif()

# 启用测试
enable_testing()
add_test(NAME CrustTests COMMAND crust_tests)
