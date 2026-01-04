cmake_minimum_required(VERSION 3.15)
project(crust_native VERSION 0.1.0 LANGUAGES C CXX)

# 使用 C++20 以支持 [[likely]]/[[unlikely]] 分支预测属性
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ============================================================================
# 对象池构造配置
# ============================================================================
# 启用 Section 对象池的自动构造
add_compile_definitions(CRUST_ENABLE_AUTO_CONSTRUCT)
message(STATUS "Section pool auto-construction enabled (safe initialization)")

# ============================================================================
# AddressSanitizer 支持
# ============================================================================
option(ENABLE_ASAN "Enable AddressSanitizer for memory debugging" OFF)

if(ENABLE_ASAN)
    message(STATUS "AddressSanitizer ENABLED")
    
    if(MSVC)
        # MSVC AddressSanitizer
        # 注意: /fsanitize=address 需要 VS 2019 16.9+ 或 VS 2022
        add_compile_options(/fsanitize=address)
        add_compile_options(/MP)

        # ASan 需要调试信息以显示源码位置
        add_compile_options(/Zi)
        add_link_options(/DEBUG)
        # 禁用警告作为错误（针对 ASan 警告 C5072）
        add_compile_options(/wd5072)
        # ASan 不兼容 /RTC，需要禁用
        string(REGEX REPLACE "/RTC[^ ]*" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        string(REGEX REPLACE "/RTC[^ ]*" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        # ASan 需要 /Zi 而不是 /ZI
        string(REPLACE "/ZI" "/Zi" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        string(REPLACE "/ZI" "/Zi" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        # 使用动态运行时库（根据配置自动选择 Debug 或 Release）
        # MultiThreadedDLL = Release, MultiThreadedDebugDLL = Debug
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        add_compile_definitions(_DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
    else()
        # GCC/Clang AddressSanitizer
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=address)
    endif()
endif()

# ============================================================================
# LZ4 压缩库
# ============================================================================
add_subdirectory(third_party/lz4)
add_compile_definitions(CRUST_USE_LZ4)
add_compile_definitions(CRUST_USE_LZ4_HC)
message(STATUS "Using LZ4 for compression")

# ============================================================================
# ZSTD 压缩库 (高压缩比，适合 Section 存储)
# ============================================================================
set(ZSTD_DIR ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)
add_library(zstd STATIC
    # Common
    ${ZSTD_DIR}/common/debug.c
    ${ZSTD_DIR}/common/entropy_common.c
    ${ZSTD_DIR}/common/error_private.c
    ${ZSTD_DIR}/common/fse_decompress.c
    ${ZSTD_DIR}/common/pool.c
    ${ZSTD_DIR}/common/threading.c
    ${ZSTD_DIR}/common/xxhash.c
    ${ZSTD_DIR}/common/zstd_common.c
    # Compress
    ${ZSTD_DIR}/compress/fse_compress.c
    ${ZSTD_DIR}/compress/hist.c
    ${ZSTD_DIR}/compress/huf_compress.c
    ${ZSTD_DIR}/compress/zstd_compress.c
    ${ZSTD_DIR}/compress/zstd_compress_literals.c
    ${ZSTD_DIR}/compress/zstd_compress_sequences.c
    ${ZSTD_DIR}/compress/zstd_compress_superblock.c
    ${ZSTD_DIR}/compress/zstd_double_fast.c
    ${ZSTD_DIR}/compress/zstd_fast.c
    ${ZSTD_DIR}/compress/zstd_lazy.c
    ${ZSTD_DIR}/compress/zstd_ldm.c
    ${ZSTD_DIR}/compress/zstd_opt.c
    ${ZSTD_DIR}/compress/zstd_preSplit.c
    ${ZSTD_DIR}/compress/zstdmt_compress.c
    # Decompress
    ${ZSTD_DIR}/decompress/huf_decompress.c
    ${ZSTD_DIR}/decompress/zstd_ddict.c
    ${ZSTD_DIR}/decompress/zstd_decompress.c
    ${ZSTD_DIR}/decompress/zstd_decompress_block.c
)
target_include_directories(zstd PUBLIC ${ZSTD_DIR})
# ZSTD 无需额外宏定义（头文件已自动处理）
add_compile_definitions(CRUST_USE_ZSTD)
message(STATUS "Using ZSTD for high-ratio compression")

# ============================================================================
# LMDB 数据库库 (V4 格式支持)
# ============================================================================
# LMDB 是 C 代码，需要单独编译
add_library(lmdb STATIC
    third_party/lmdb/mdb.c
    third_party/lmdb/midl.c
)
target_include_directories(lmdb PUBLIC ${CMAKE_SOURCE_DIR}/third_party/lmdb)

# Windows 需要 ntdll
if(WIN32)
    target_link_libraries(lmdb PRIVATE ntdll)
endif()

message(STATUS "Using LMDB for V4 storage format")

# ============================================================================
# mimalloc 集成（高性能内存分配器）
# ============================================================================
option(USE_MIMALLOC "Use mimalloc for memory allocation" ON)

# 注意：ASan 与 mimalloc 可能冲突，建议测试时禁用 mimalloc
if(ENABLE_ASAN AND USE_MIMALLOC)
    message(WARNING "AddressSanitizer is enabled with mimalloc. Consider using -DUSE_MIMALLOC=OFF for better ASan coverage.")
endif()

if(USE_MIMALLOC)
    # 静态链接 mimalloc
    set(MI_BUILD_SHARED OFF CACHE BOOL "Build mimalloc shared library")
    set(MI_BUILD_STATIC ON CACHE BOOL "Build mimalloc static library")
    set(MI_BUILD_TESTS OFF CACHE BOOL "Build mimalloc tests")
    set(MI_BUILD_OBJECT OFF CACHE BOOL "Build mimalloc object library")
    
    add_subdirectory(third_party/mimalloc)
    
    # 启用 mimalloc
    add_compile_definitions(CRUST_USE_MIMALLOC)
    message(STATUS "Using mimalloc for memory allocation")
endif()

# ============================================================================
# MSVC 编译优化
# ============================================================================
if(MSVC)
    # /MP - 多处理器并行编译，加速编译
    add_compile_options(/MP)
    message(STATUS "MSVC multi-processor compilation enabled (/MP)")
endif()

# 头文件目录
include_directories(${CMAKE_SOURCE_DIR}/include)

# 定义导出宏
add_compile_definitions(CRUST_EXPORTS)

# 源文件列表
set(CRUST_SOURCES
    # Logger 模块
    src/Logger.cpp
    
    # Section 模块
    src/section/Section.cpp
    # src/section/Palette.cpp  # 已废弃，移至 deprecated/
    
    # Memory 模块
    # src/memory/MemoryPool.cpp  # 暂时不用,依赖旧 API
    src/memory/GlobalPools.cpp
    src/memory/GlobalStats.cpp
    # src/memory/GlobalComplexDataStore.cpp  # 已废弃，移至 deprecated/
    # src/memory/SectionAllocator.cpp  # 已删除，直接使用 SectionDataPool
    src/memory/SectionComplexData.cpp
    # src/memory/SectionDataPool.cpp  # 已废弃，移至 deprecated/，使用 FixedObjectPool 模板实现
    # src/memory/SectionPool.cpp  # 已迁移到头文件，使用 FixedObjectPool 实现
    # src/memory/ChunkColumnPool.cpp  # 已迁移到头文件，使用 FixedObjectPool 实现
    src/memory/SWMRNibbleArray.cpp
    src/memory/SectionTickData.cpp
    src/memory/SectionEntityData.cpp
    src/memory/SectionStructureData.cpp
    src/memory/OverflowPool.cpp
    src/memory/UnifiedComplexData.cpp
    src/memory/UnifiedComplexDataStore.cpp
    src/memory/ContainerStorage.cpp
    
    # Scheduler 模块
    src/scheduler/TickScheduler.cpp
    
    # Spatial 模块
    # src/spatial/SectionIndex.cpp  # 暂时不用,依赖旧 API
    
    # Sync 模块
    # src/sync/DirtyTracker.cpp  # 已废弃
    # src/sync/TypedDirtyTracker.cpp  # 已废弃，使用 GlobalDirtyTracker
    src/sync/GlobalDirtyTracker.cpp
    
    # World 模块
    src/world/World.cpp
    src/world/ChunkColumn.cpp
    
    # Generation 模块 (Section 粒度地形生成)
    # 注意：SectionDependency 已移至 Java 侧实现，C++ 端不再需要
    # 调度器和依赖检查完全在 Java，通过 FFM 直读 sectionStatus_[256] 缓存
    
    # Lighting 模块
    src/lighting/LightEngine.cpp
    
    # Generator 模块
    src/generator/ChunkGenerator.cpp
    src/generator/density_ir.cpp
    
    # IO 模块
    src/io/CrustRegionMmapIO.cpp
    src/io/CrustRegionCompressedIO.cpp
    
    # IO V4 格式 (LMDB backend)
    src/io/CrustLMDB.cpp
    src/io/CrustRegionV4.cpp
    src/io/CrustRegionManagerV4.cpp
    
    # IO 网络编解码模块
    src/io/VarInt.cpp
    src/io/BitStorage.cpp
    src/io/NetworkPalette.cpp
    # src/io/SectionCodec.cpp  # 已废弃，移至 deprecated/io/
    # src/io/LightCodec.cpp    # 已废弃，移至 deprecated/io/
    src/io/NetworkCodec.cpp
    src/io/SectionDirectCodec.cpp
    
    # BlockState Registry
    src/BlockStateRegistry.cpp
    
    # API 导出
    src/api/api_world.cpp
    src/api/api_block.cpp
    src/api/api_section.cpp
    src/api/api_handle.cpp
    src/api/api_misc.cpp
    src/api/api_generator.cpp
    src/api/api_section_data.cpp
    src/api/api_blockentity.cpp
    src/api/api_lighting.cpp
    src/api/api_region_io.cpp
    # src/api/api_region_manager.cpp  # 已废弃，使用 V4 版本
    src/api/api_region_manager_v4.cpp  # V4 版本 (LMDB 后端)
    src/api/api_tick.cpp
    src/api/api_entity.cpp
    src/api/api_structure.cpp
    src/api/api_container.cpp
    src/api/api_density_ir.cpp
    
    # IO 模块
    src/io/CrustRegionManager.cpp
)

# 创建动态库
add_library(crust_native SHARED ${CRUST_SOURCES})

# 链接 LZ4
target_link_libraries(crust_native PRIVATE lz4)
target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party/lz4)

# 链接 ZSTD
target_link_libraries(crust_native PRIVATE zstd)
target_include_directories(crust_native PRIVATE ${ZSTD_DIR})

# 链接 LMDB
target_link_libraries(crust_native PRIVATE lmdb)
target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party/lmdb)

# 添加 ankerl::unordered_dense (header-only)
target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party)

# 链接 mimalloc
if(USE_MIMALLOC)
    target_link_libraries(crust_native PRIVATE mimalloc-static)
    target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party/mimalloc/include)
endif()

# 设置输出目录（适用于所有配置，包括 MSVC 的 Debug/Release）
set_target_properties(crust_native PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/../run/native"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/../run/native"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/../run/native"
    # MSVC 需要为每个配置单独设置
    LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/../run/native"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/../run/native"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/../run/native"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/../run/native"
    ARCHIVE_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/../run/native"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/../run/native"
)

# Windows 特定设置
if(WIN32)
    set_target_properties(crust_native PROPERTIES
        PREFIX ""
        SUFFIX ".dll"
    )
endif()

# Linux 特定设置
if(UNIX AND NOT APPLE)
    set_target_properties(crust_native PROPERTIES
        PREFIX "lib"
        SUFFIX ".so"
    )
    target_link_libraries(crust_native pthread)
endif()

# macOS 特定设置
if(APPLE)
    set_target_properties(crust_native PROPERTIES
        PREFIX "lib"
        SUFFIX ".dylib"
    )
endif()

# 启用位置无关代码（对于共享库是必需的）
set_target_properties(crust_native PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ============================================================================
# 测试构建（可选）
# ============================================================================
option(BUILD_TESTS "Build unit tests" OFF)

if(BUILD_TESTS)
    message(STATUS "Building tests enabled")
    add_subdirectory(tests)
endif()
