cmake_minimum_required(VERSION 3.15)
project(crust_native VERSION 0.1.0 LANGUAGES C CXX)

# 使用 C++20 以支持 [[likely]]/[[unlikely]] 分支预测属性
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 强制 UTF-8 源码编码 (MSVC 默认 code page 936 会导致中文注释解析失败)
if(MSVC)
    add_compile_options(/utf-8)
endif()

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
# GPU Debug Readback 支持
# ============================================================================
option(CRUST_GPU_DEBUG_READBACK "Enable GPU debug readback for intermediate data inspection" OFF)

if(CRUST_GPU_DEBUG_READBACK)
    message(STATUS "GPU Debug Readback ENABLED - Segmented execution with CPU intervention")
    add_compile_definitions(CRUST_GPU_DEBUG_READBACK=1)
else()
    message(STATUS "GPU Debug Readback DISABLED - Chained execution for optimal performance")
    add_compile_definitions(CRUST_GPU_DEBUG_READBACK=0)
endif()

# ============================================================================
# 最低日誌級別 (compile-time)
# ============================================================================
# 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR
# 低於此級別的 LOG_* 宏在編譯時完全消除 (zero overhead)
set(CRUST_MIN_LOG_LEVEL "0" CACHE STRING "Minimum log level (0=DEBUG,1=INFO,2=WARN,3=ERROR)")
add_compile_definitions(CRUST_MIN_LOG_LEVEL=${CRUST_MIN_LOG_LEVEL})
message(STATUS "Minimum log level: ${CRUST_MIN_LOG_LEVEL}")

# ============================================================================
# Vulkan GPU 计算支持
# ============================================================================
option(USE_VULKAN "Enable Vulkan GPU compute support" ON)
option(CRUST_BUILD_GPU_LEGACY_EXECUTORS "Build legacy standalone GPU executors and their old tests" OFF)

# 允许手动指定 Vulkan SDK 路径
set(VULKAN_SDK_PATH "" CACHE PATH "Path to Vulkan SDK (e.g., D:/VulkanSDK/1.3.xxx)")

if(USE_VULKAN)
    # 如果手动指定了路径，设置环境变量
    if(VULKAN_SDK_PATH AND EXISTS "${VULKAN_SDK_PATH}")
        set(ENV{VULKAN_SDK} "${VULKAN_SDK_PATH}")
        set(Vulkan_INCLUDE_DIR "${VULKAN_SDK_PATH}/Include")
        set(Vulkan_LIBRARY "${VULKAN_SDK_PATH}/Lib/vulkan-1.lib")
        message(STATUS "Using manual Vulkan SDK path: ${VULKAN_SDK_PATH}")
    elseif(DEFINED ENV{VULKAN_SDK})
        # 使用环境变量
        set(VULKAN_SDK_PATH "$ENV{VULKAN_SDK}")
        message(STATUS "Using VULKAN_SDK environment variable: ${VULKAN_SDK_PATH}")
    else()
        # 尝试常见安装位置
        if(WIN32)
            set(VULKAN_SEARCH_PATHS
                "D:/VulkanSDK"
                "C:/VulkanSDK"
                "$ENV{USERPROFILE}/VulkanSDK"
            )
        elseif(APPLE)
            set(VULKAN_SEARCH_PATHS
                "$ENV{HOME}/VulkanSDK"
                "/usr/local/share/vulkan"
            )
        else()
            set(VULKAN_SEARCH_PATHS
                "$ENV{HOME}/VulkanSDK"
                "/usr/share/vulkan"
            )
        endif()
        
        foreach(SEARCH_PATH ${VULKAN_SEARCH_PATHS})
            if(EXISTS "${SEARCH_PATH}")
                # 查找最新版本目录
                file(GLOB VULKAN_VERSIONS "${SEARCH_PATH}/1.*" "${SEARCH_PATH}/macOS")
                if(VULKAN_VERSIONS)
                    list(SORT VULKAN_VERSIONS ORDER DESCENDING)
                    list(GET VULKAN_VERSIONS 0 LATEST_VERSION)
                    set(VULKAN_SDK_PATH "${LATEST_VERSION}")
                    set(ENV{VULKAN_SDK} "${VULKAN_SDK_PATH}")
                    if(WIN32)
                        set(Vulkan_INCLUDE_DIR "${VULKAN_SDK_PATH}/Include")
                        set(Vulkan_LIBRARY "${VULKAN_SDK_PATH}/Lib/vulkan-1.lib")
                    elseif(APPLE)
                        set(Vulkan_INCLUDE_DIR "${VULKAN_SDK_PATH}/MoltenVK/include")
                        set(Vulkan_LIBRARY "${VULKAN_SDK_PATH}/MoltenVK/dylib/macOS/libMoltenVK.dylib")
                    endif()
                    message(STATUS "Found Vulkan SDK at: ${VULKAN_SDK_PATH}")
                    break()
                endif()
            endif()
        endforeach()
    endif()
    
    # 查找 Vulkan SDK
    find_package(Vulkan QUIET)
    
    if(Vulkan_FOUND)
        message(STATUS "Vulkan SDK found: ${Vulkan_INCLUDE_DIRS}")
        message(STATUS "Vulkan library: ${Vulkan_LIBRARIES}")
        
        # VOLK - Vulkan 函数加载器 (Meta-loader)
        # 使用 VOLK 可以避免手动加载 Vulkan 函数指针
        set(VOLK_STATIC_DEFINES ON CACHE BOOL "Define VOLK_STATIC_DEFINES for static linking")
        set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "Don't pull in Vulkan headers, we use our own")
        set(VOLK_INSTALL OFF CACHE BOOL "Don't install VOLK")
        add_subdirectory(third_party/volk)
        # VOLK 需要 Vulkan SDK 的头文件路径
        target_include_directories(volk PUBLIC ${Vulkan_INCLUDE_DIRS})
        message(STATUS "Using VOLK for Vulkan function loading")
        
        # VMA - Vulkan Memory Allocator (AMD)
        # 强烈推荐：处理显存分配、对齐、块分配等复杂逻辑
        set(VMA_STATIC_VULKAN_FUNCTIONS OFF CACHE BOOL "Use VOLK for function loading")
        set(VMA_DYNAMIC_VULKAN_FUNCTIONS ON CACHE BOOL "Use dynamic Vulkan functions via VOLK")
        add_subdirectory(third_party/vma)
        # VMA 是 INTERFACE 库，需要用 INTERFACE 而不是 PUBLIC
        target_include_directories(VulkanMemoryAllocator INTERFACE ${Vulkan_INCLUDE_DIRS})
        message(STATUS "Using VMA (Vulkan Memory Allocator) for GPU memory management")
        
        # GLM - OpenGL Mathematics
        # 与 GLSL 类型内存布局完全兼容
        set(GLM_ENABLE_CXX_20 ON CACHE BOOL "Enable C++20 features in GLM")
        set(GLM_BUILD_TESTS OFF CACHE BOOL "Don't build GLM tests")
        add_subdirectory(third_party/glm)
        message(STATUS "Using GLM for mathematics")
        
        # Shaderc - 运行时 GLSL 到 SPIR-V 编译
        # 优先使用 SHADERC_STATIC_LIB 环境变量指定的静态库
        # 这避免了与 mimalloc 等自定义分配器的冲突
        if(DEFINED ENV{SHADERC_STATIC_LIB} AND EXISTS "$ENV{SHADERC_STATIC_LIB}")
            set(SHADERC_LIB "$ENV{SHADERC_STATIC_LIB}" CACHE FILEPATH "Shaderc static library" FORCE)
            message(STATUS "Using SHADERC_STATIC_LIB from environment: ${SHADERC_LIB}")
        else()
            # 回退到动态查找
            find_library(SHADERC_LIB 
                NAMES shaderc_combined shaderc_shared shaderc
                PATHS 
                    "$ENV{VULKAN_SDK}/Lib"
                    "$ENV{VULKAN_SDK}/lib"
                    "/usr/local/lib"
                    "/opt/homebrew/lib"
                DOC "Shaderc combined library for runtime GLSL compilation"
            )
        endif()
        if(SHADERC_LIB)
            message(STATUS "Shaderc found: ${SHADERC_LIB}")
            add_compile_definitions(CRUST_HAS_SHADERC)
        else()
            message(WARNING "Shaderc not found. Runtime GLSL compilation will not be available.")
            message(WARNING "在 macOS 上可以使用 'nix develop' 或 'brew install shaderc'")
        endif()
        
        # Vulkan-Hpp - 官方 C++ RAII 包装器 (header-only)
        # 提供更现代的 C++ 风格 API，避免繁琐的 C 结构体初始化
        # 使用方式: #include <vulkan/vulkan.hpp> 或 <vulkan/vulkan_raii.hpp>
        message(STATUS "Using Vulkan-Hpp for modern C++ Vulkan bindings")
        add_compile_definitions(CRUST_HAS_VULKAN_HPP)
        
        add_compile_definitions(CRUST_USE_VULKAN)
    else()
        message(WARNING "Vulkan SDK not found. GPU compute support will be disabled.")
        message(WARNING "Install Vulkan SDK from https://vulkan.lunarg.com/sdk/home")
        set(USE_VULKAN OFF)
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

# 测试时建议禁用 mimalloc override 以避免与第三方库冲突
if(BUILD_TESTS AND USE_MIMALLOC)
    message(STATUS "BUILD_TESTS=ON: Disabling mimalloc malloc override to avoid conflicts")
    set(MI_OVERRIDE OFF CACHE BOOL "Override standard malloc (disabled for tests)" FORCE)
    set(MI_OSX_INTERPOSE OFF CACHE BOOL "Use interpose (disabled for tests)" FORCE)
endif()

if(USE_MIMALLOC)
    # 检查 mimalloc 是否存在
    if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/mimalloc/CMakeLists.txt")
        # 静态链接 mimalloc
        set(MI_BUILD_SHARED OFF CACHE BOOL "Build mimalloc shared library")
        set(MI_BUILD_STATIC ON CACHE BOOL "Build mimalloc static library")
        set(MI_BUILD_TESTS OFF CACHE BOOL "Build mimalloc tests")
        set(MI_BUILD_OBJECT OFF CACHE BOOL "Build mimalloc object library")
        
        add_subdirectory(third_party/mimalloc)
        
        # 启用 mimalloc
        add_compile_definitions(CRUST_USE_MIMALLOC)
        message(STATUS "Using mimalloc for memory allocation")
    else()
        message(WARNING "mimalloc not found in third_party/. Disabling mimalloc support.")
        message(WARNING "Run 'git submodule update --init' to fetch mimalloc or use -DUSE_MIMALLOC=OFF")
        set(USE_MIMALLOC OFF)
    endif()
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
    # src/memory/GlobalStats.cpp  # 已删除，不再需要统计功能
    src/memory/SharedMemoryArena.cpp
    # src/memory/GlobalComplexDataStore.cpp  # 已废弃，移至 deprecated/
    # src/memory/SectionAllocator.cpp  # 已删除，直接使用 SectionDataPool
    src/memory/SectionComplexData.cpp
    # src/memory/SectionDataPool.cpp  # 已废弃，移至 deprecated/，使用 FixedObjectPool 模板实现
    # src/memory/SectionPool.cpp  # 已迁移到头文件，使用 FixedObjectPool 实现
    # src/memory/ChunkColumnPool.cpp  # 已迁移到头文件，使用 FixedObjectPool 实现
    # Per-World Pool 实例构造函数实现 (新)
    src/memory/SectionPool.cpp
    src/memory/SectionDataPool.cpp
    src/memory/ChunkColumnPool.cpp
    src/memory/SWMRNibbleArray.cpp
    src/memory/SectionTickData.cpp
    src/memory/SectionEntityData.cpp
    src/memory/SectionStructureData.cpp
    src/memory/OverflowPool.cpp
    src/memory/UnifiedComplexData.cpp
    src/memory/UnifiedComplexDataStore.cpp
    src/memory/ContainerStorage.cpp
    
    # IPC 模块
    src/ipc/SharedRegistry.cpp
    src/ipc/IpcRingBuffer.cpp
    src/ipc/IpcService.cpp
    src/ipc/IpcWatchdog.cpp
    src/ipc/ProcessRegistry.cpp
    
    # Scheduler 模块
    src/scheduler/TickScheduler.cpp
    src/scheduler/ServiceScheduler.cpp
    src/scheduler/GpuGenerationService.cpp
    src/scheduler/GpuPipelineExecutor.cpp
    src/scheduler/BeardifierSubmitRing.cpp
    
    # Spatial 模块
    # src/spatial/SectionIndex.cpp  # 暂时不用,依赖旧 API
    
    # Sync 模块
    # src/sync/DirtyTracker.cpp  # 已废弃 (旧版本)
    # src/sync/TypedDirtyTracker.cpp  # 已废弃，使用 GlobalDirtyTracker
    # src/sync/GlobalDirtyTracker.cpp
    src/sync/SharedDirtyTracker.cpp
    src/sync/DirtyTracker.cpp           # Per-World DirtyTracker (新)
    
    # World 模块
    src/world/World.cpp
    src/world/WorldContext.cpp          # Per-World 资源管理 (新)
    src/world/ChunkColumn.cpp
    # src/world/SharedRegionTable.cpp  # 已废弃，使用 Per-World RegionTable
    src/world/RegionTable.cpp           # Per-World RegionTable (新)
    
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
    src/api/api_column.cpp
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
    src/api/api_scheduler.cpp    
    # IO 模块
    src/io/CrustRegionManager.cpp
)

# ============================================================================
# GPU 计算模块 (条件编译)
# ============================================================================
if(USE_VULKAN AND Vulkan_FOUND)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    file(GLOB_RECURSE WORLDGEN_SHADER_TEMPLATE_FILES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/shaders/worldgen/*.glsl"
        "${CMAKE_SOURCE_DIR}/shaders/worldgen/*.glsl.in"
    )
    set(WORLDGEN_SHADER_SOURCES_GENERATED
        "${CMAKE_BINARY_DIR}/generated/gpu/WorldgenShaderSources.cpp"
    )
    add_custom_command(
        OUTPUT "${WORLDGEN_SHADER_SOURCES_GENERATED}"
        COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_SOURCE_DIR}/tools/embed_worldgen_shaders.py"
            --root "${CMAKE_SOURCE_DIR}/shaders/worldgen"
            --out "${WORLDGEN_SHADER_SOURCES_GENERATED}"
        DEPENDS
            "${CMAKE_SOURCE_DIR}/tools/embed_worldgen_shaders.py"
            ${WORLDGEN_SHADER_TEMPLATE_FILES}
        COMMENT "Embedding worldgen shader sources"
        VERBATIM
    )

    set(GPU_SOURCES
        src/gpu/VmaImpl.cpp
        src/gpu/VulkanCore.cpp
        src/gpu/ResourceSystem.cpp
        src/gpu/PipelineSystem.cpp
        src/gpu/ShaderBuilder.cpp
        "${WORLDGEN_SHADER_SOURCES_GENERATED}"
        src/gpu/BuiltinIRNodeGenerators.cpp
        src/gpu/SyncBridge.cpp
        src/gpu/ir_compiler.cpp
        src/gpu/ir_compiler_visitors.cpp
        src/gpu/ir_plugin.cpp
        src/gpu/sampling_config.cpp
        src/gpu/gpu_data_packer.cpp
        src/gpu/IRCacheAnalyzer.cpp
        src/gpu/biome_bvh.cpp
        src/gpu/VerticalExistenceGpuExecutor.cpp
        src/gpu/GpuRegionCache2DPool.cpp
        src/gpu/SectionSchedulingHelper.cpp
        # Phase 1: GPU Section Generator Infrastructure
        # Phase 1.5: Biome GPU Executor
        src/gpu/BiomeGpuExecutor.cpp
        # Phase 2.5: Aquifer Grid GPU Executor
        src/gpu/AquiferGridGpuExecutor.cpp
        # Phase 3: Section Batch Generation Queue (New Design)
        src/gpu/SectionBatchQueue.cpp
        src/gpu/SectionCommandRecorder.cpp
        src/gpu/SectionFrameRing.cpp
        src/gpu/SectionGpuExecutor.cpp
        src/gpu/SectionPipelineResources.cpp
        src/gpu/SectionReadback.cpp
        src/gpu/SectionSynchronousBatch.cpp
        src/gpu/SectionTaskUploader.cpp
        # Phase 1 Refactor: Flattened Task Architecture
        src/gpu/FlatTaskBuilder.cpp

        # Unified World Generator
        src/gpu/WorldGenerator.cpp

        # GPU Runner API (benchmark directory generation)
        src/api/api_gpu_runner.cpp
    )

    if(CRUST_BUILD_GPU_LEGACY_EXECUTORS)
        list(APPEND GPU_SOURCES
            src/gpu/legacy/ComputeEngine.cpp
            src/gpu/legacy/IRGpuExecutor.cpp
            src/gpu/legacy/PerlinSimplexGpuExecutor.cpp
            src/gpu/legacy/BiomeBVHGpuExecutor.cpp
        )
        message(STATUS "Legacy GPU executor sources added to build")
    else()
        message(STATUS "Legacy GPU executor sources excluded from default build")
    endif()

    list(APPEND CRUST_SOURCES ${GPU_SOURCES})
    message(STATUS "GPU compute sources added to build")
endif()

# ============================================================================
# 创建 OBJECT 库（供测试和主库共享）
# ============================================================================
# OBJECT 库编译一次，可同时用于动态库和测试可执行文件
add_library(crust_core OBJECT ${CRUST_SOURCES})

# 设置 crust_core 属性
set_target_properties(crust_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
)

# crust_core 的头文件目录
target_include_directories(crust_core PUBLIC
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party
    ${CMAKE_SOURCE_DIR}/third_party/lz4
    ${CMAKE_SOURCE_DIR}/third_party/zstd/lib
    ${CMAKE_SOURCE_DIR}/third_party/lmdb
)

# crust_core 的编译定义
target_compile_definitions(crust_core PUBLIC
    CRUST_EXPORTS
)

# crust_core 链接第三方库的头文件
if(USE_VULKAN AND Vulkan_FOUND)
    target_include_directories(crust_core PUBLIC
        ${Vulkan_INCLUDE_DIRS}
        ${CMAKE_SOURCE_DIR}/third_party/volk
        ${CMAKE_SOURCE_DIR}/third_party/vma/include
        ${CMAKE_SOURCE_DIR}/third_party/glm
    )
    target_compile_definitions(crust_core PUBLIC
        CRUST_USE_VULKAN
        CRUST_HAS_VULKAN_HPP
    )
    if(SHADERC_LIB)
        target_compile_definitions(crust_core PUBLIC CRUST_HAS_SHADERC)
    endif()
endif()

if(USE_MIMALLOC)
    target_include_directories(crust_core PUBLIC 
        ${CMAKE_SOURCE_DIR}/third_party/mimalloc/include
    )
    target_compile_definitions(crust_core PUBLIC CRUST_USE_MIMALLOC)
endif()

# ============================================================================
# 创建动态库
# ============================================================================
add_library(crust_native SHARED $<TARGET_OBJECTS:crust_core>)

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

# 链接 Vulkan 相关库
if(USE_VULKAN AND Vulkan_FOUND)
    # VOLK (Vulkan 函数加载器)
    target_link_libraries(crust_native PRIVATE volk)
    target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party/volk)
    
    # VMA (Vulkan Memory Allocator) - header-only
    target_link_libraries(crust_native PRIVATE VulkanMemoryAllocator)
    target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party/vma/include)
    
    # GLM (Mathematics)
    target_link_libraries(crust_native PRIVATE glm)
    target_include_directories(crust_native PRIVATE ${CMAKE_SOURCE_DIR}/third_party/glm)
    
    # Vulkan SDK headers (包含 vulkan.hpp, vulkan_raii.hpp 等现代 C++ 绑定)
    # 不使用 third_party/vulkan-hpp，直接使用 SDK 自带的版本以确保兼容性
    target_include_directories(crust_native PRIVATE ${Vulkan_INCLUDE_DIRS})
    
    # Shaderc (如果找到)
    if(SHADERC_LIB)
        target_link_libraries(crust_native PRIVATE ${SHADERC_LIB})
        target_include_directories(crust_native PRIVATE "$ENV{VULKAN_SDK}/Include")
        add_compile_definitions(CRUST_HAS_SHADERC)
    endif()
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
    # macOS 需要链接线程库
    target_link_libraries(crust_native PRIVATE pthread)
endif()

# 启用位置无关代码（对于共享库是必需的）
set_target_properties(crust_native PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ============================================================================
# 定义 crust_deps 接口库（供测试链接所有依赖）
# ============================================================================
add_library(crust_deps INTERFACE)

target_link_libraries(crust_deps INTERFACE
    lz4
    zstd
    lmdb
)

if(USE_MIMALLOC)
    target_link_libraries(crust_deps INTERFACE mimalloc-static)
endif()

if(USE_VULKAN AND Vulkan_FOUND)
    target_link_libraries(crust_deps INTERFACE
        volk
        VulkanMemoryAllocator
        glm
    )
    if(SHADERC_LIB)
        target_link_libraries(crust_deps INTERFACE ${SHADERC_LIB})
    endif()
endif()

# 平台特定依赖
if(UNIX AND NOT APPLE)
    target_link_libraries(crust_deps INTERFACE pthread)
endif()
if(APPLE)
    target_link_libraries(crust_deps INTERFACE pthread)
endif()

# ============================================================================
# 测试构建（可选）
# ============================================================================
option(BUILD_TESTS "Build unit tests" ON)

if(BUILD_TESTS)
    message(STATUS "Building tests enabled")
    enable_testing()
    add_subdirectory(tests)
endif()
