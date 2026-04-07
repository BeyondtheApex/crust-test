/**
 * Crust API - 纯 C 头文件 (自动生成，供 jextract 使用)
 * 
 * 此文件由 generate_c_header.py 自动生成，请勿手动修改！
 * 源文件: crust_api.h
 * 
 * 生成命令: python generate_c_header.py
 */

#ifndef CRUST_API_C_H
#define CRUST_API_C_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* 导出宏 */
#ifdef _WIN32
    #ifdef CRUST_EXPORTS
        #define CRUST_API __declspec(dllexport)
    #else
        #define CRUST_API __declspec(dllimport)
    #endif
#else
    #define CRUST_API __attribute__((visibility("default")))
#endif

/* 从 crust_core.h 提取的常量 */
#define CRUST_SECTION_SIZE 16
#define CRUST_SECTION_VOLUME 4096
#define CRUST_AIR_BLOCK_ID 0

/* Section 对象大小 (64 字节) */
#define CRUST_SECTION_OBJECT_SIZE 64

/* SectionData 大小 (12416 字节) */
#define CRUST_SECTION_DATA_SIZE 12416

/* Section 对象内偏移量 */
#define CRUST_SECTION_OFFSET_LOD_HEADER         0x00
#define CRUST_SECTION_OFFSET_DOMINANT_BLOCK     0x00
#define CRUST_SECTION_OFFSET_NON_EMPTY_COUNT    0x02
#define CRUST_SECTION_OFFSET_TICKING_COUNT      0x04
#define CRUST_SECTION_OFFSET_FLUID_COUNT        0x06
#define CRUST_SECTION_OFFSET_STATE              0x0C
#define CRUST_SECTION_OFFSET_FLAGS              0x0D
#define CRUST_SECTION_OFFSET_BIOME_PALETTE_SIZE 0x0E
#define CRUST_SECTION_OFFSET_DATA_HANDLE        0x10
#define CRUST_SECTION_OFFSET_VERSION            0x14
#define CRUST_SECTION_OFFSET_DOMINANT_BIOME     0x18
#define CRUST_SECTION_OFFSET_GENERATION_STATUS  0x1A
#define CRUST_SECTION_OFFSET_UNIFIED_COMPLEX_ID 0x1C

/* GenerationStatus 枚举 (Section 粒度地形生成状态) */
#define CRUST_GENERATION_STATUS_EMPTY           0
#define CRUST_GENERATION_STATUS_STRUCTURE_STARTS 1
#define CRUST_GENERATION_STATUS_STRUCTURE_REFS  2
/* BIOMES merged into NOISE — GPU handles biomes + noise together */
#define CRUST_GENERATION_STATUS_NOISE           3
#define CRUST_GENERATION_STATUS_SURFACE         4
#define CRUST_GENERATION_STATUS_CARVERS         5
#define CRUST_GENERATION_STATUS_FEATURES        6
#define CRUST_GENERATION_STATUS_INITIALIZE_LIGHT 7
#define CRUST_GENERATION_STATUS_LIGHT           8
#define CRUST_GENERATION_STATUS_SPAWN           9
#define CRUST_GENERATION_STATUS_FULL            10

/* Section 标志位 */
#define CRUST_SECTION_FLAG_UNSAVED             0x01
#define CRUST_SECTION_FLAG_NEEDS_LIGHT_UPDATE  0x02
#define CRUST_SECTION_FLAG_LIGHT_INITIALIZED   0x04

/* SectionData 内偏移量 */
#define CRUST_SECTIONDATA_OFFSET_STATE          0x00
#define CRUST_SECTIONDATA_OFFSET_BIOME_PALETTE  0x02
#define CRUST_SECTIONDATA_OFFSET_VERSION        0x18
#define CRUST_SECTIONDATA_OFFSET_BIOME_INDICES  0x20
#define CRUST_SECTIONDATA_OFFSET_BIOME_PALETTE_DATA 0x60
#define CRUST_SECTIONDATA_OFFSET_BLOCK_DATA     0x80
#define CRUST_SECTIONDATA_OFFSET_BLOCK_LIGHT    0x2080
#define CRUST_SECTIONDATA_OFFSET_SKY_LIGHT      0x2880

/* SectionState 枚举 */
#define CRUST_STATE_EMPTY     0
#define CRUST_STATE_UNIFORM   1
#define CRUST_STATE_LOD_ONLY  2
#define CRUST_STATE_INFLATED  3

/* ============================================================================ */
/* ChunkColumn 内存布局常量 (用于 FFM 直接内存访问)                             */
/* ============================================================================ */
/*
 * 注意: 第一个成员是 World* world_ 指针 (8 bytes)
 * 所有偏移量相对于 ChunkColumn 对象起始地址
 * alignas(64) 的 heightmapData_ 使其从固定偏移量 1152 开始
 */

/* World 指针 (FFM 不应访问) */
#define CRUST_COLUMN_OFFSET_WORLD                0   /* World* (8 bytes, FFM skip) */

/* Bitmask 区域 (每个 Section 1 bit, 256 bits = 4 x uint64_t) */
#define CRUST_COLUMN_OFFSET_EXISTS_MASK          8   /* uint64_t[4], 32 bytes */
#define CRUST_COLUMN_OFFSET_NONEMPTY_MASK       40   /* uint64_t[4], 32 bytes */
#define CRUST_COLUMN_SIZE_BITMASK               32

/* Section 句柄数组 (内联，支持跨进程共享内存访问) */
#define CRUST_COLUMN_OFFSET_SECTION_HANDLES     72   /* uint32_t[256], 1024 bytes */
#define CRUST_COLUMN_SECTION_HANDLES_COUNT     256   /* 每个 Section 一个句柄 */
#define CRUST_COLUMN_SECTION_HANDLES_SIZE     1024   /* 256 × 4 bytes */

/* 坐标区域 */
#define CRUST_COLUMN_OFFSET_CHUNK_X           1096   /* int32_t */
#define CRUST_COLUMN_OFFSET_CHUNK_Z           1100   /* int32_t */

/* 统计缓存区域 */
#define CRUST_COLUMN_OFFSET_SECTION_COUNT     1104   /* int16_t */
#define CRUST_COLUMN_OFFSET_CACHED_TOP_Y      1106   /* int16_t */
#define CRUST_COLUMN_OFFSET_CACHED_BOTTOM_Y   1108   /* int16_t */
#define CRUST_COLUMN_OFFSET_FLAGS_COL         1110   /* uint16_t */

/* 高度图区域 (4种类型，每种 256 x int16_t = 512 bytes) */
/* 注: alignas(64) 使高度图从 1152 开始，恰好在 64 字节边界 */
#define CRUST_COLUMN_OFFSET_HEIGHTMAP         1152   /* alignas(64), 2048 bytes total */
#define CRUST_COLUMN_HEIGHTMAP_STRIDE          512
#define CRUST_COLUMN_HEIGHTMAP_WORLD_SURFACE  1152   /* offset for WORLD_SURFACE */
#define CRUST_COLUMN_HEIGHTMAP_MOTION_BLOCKING 1664  /* offset for MOTION_BLOCKING */
#define CRUST_COLUMN_HEIGHTMAP_OCEAN_FLOOR    2176   /* offset for OCEAN_FLOOR */
#define CRUST_COLUMN_HEIGHTMAP_MOTION_NO_LEAF 2688   /* offset for MOTION_BLOCKING_NO_LEAVES */

/* Phase A 生成元数据区域 */
#define CRUST_COLUMN_OFFSET_SURFACE_SECTION_Y 3200   /* int8_t[16][16], 256 bytes */
#define CRUST_COLUMN_OFFSET_NEEDS_GEN_MASK    3456   /* uint64_t[4], 32 bytes */
#define CRUST_COLUMN_OFFSET_COMPLETED_MASK    3488   /* uint64_t[4], 32 bytes */

/* VE 轻量化结果 (8 bytes, alignas(8)) */
#define CRUST_COLUMN_OFFSET_VE_RESULT         3520   /* LightweightVEResult, 8 bytes */
#define CRUST_COLUMN_VE_RESULT_SIZE              8   /* sizeof(LightweightVEResult) */

/* VE 计算完成标志偏移 (在 veResult_ 内) - 注意: 结构已简化 */
#define CRUST_COLUMN_OFFSET_VE_COMPUTED       3520   /* veResult_ flags byte (包含 computed bit) */
#define CRUST_COLUMN_OFFSET_PHASE_A_COMPUTED  3520   /* 别名, 已弃用 */

/* Cache2DGrid (704 bytes, alignas(16), 11 种噪声 × 16 采样点 (4×4)) */
#define CRUST_COLUMN_OFFSET_CACHE2D_GRID      3536   /* Cache2DGrid, 704 bytes */
#define CRUST_COLUMN_CACHE2D_GRID_SIZE         704   /* sizeof(Cache2DGrid), 11×16×4 */

/* GPU 缓存槽位索引 */
#define CRUST_COLUMN_OFFSET_GPU_CACHE_SLOT    4240   /* int32_t */

/* Section 状态缓存区域 (调度器专用) */
/* Java 调度器可通过 FFM 直接读取此连续数组，避免指针追逐 */
#define CRUST_COLUMN_OFFSET_SECTION_STATUS    4288   /* uint8_t[256], 256 bytes */
#define CRUST_COLUMN_SECTION_STATUS_COUNT      256   /* 每个 Section 一个字节 */

/* GPU 延遲釋放機制 */
#define CRUST_COLUMN_OFFSET_GPU_INFLIGHT_COUNT 4544  /* atomic<uint32_t> (4 bytes) */
#define CRUST_COLUMN_OFFSET_POOL_HANDLE       4548   /* uint32_t (4 bytes) */

/* ChunkColumn 总大小 */
#define CRUST_COLUMN_SIZE                     4608

/* Bitmask 操作辅助常量 */
#define CRUST_BITMASK_LONGS                      4
#define CRUST_BITMASK_BITS_PER_LONG             64

/* Section Y 范围与转换 */
#define CRUST_SECTION_Y_OFFSET                 128
#define CRUST_SECTION_Y_MIN                   -128
#define CRUST_SECTION_Y_MAX                    127
#define CRUST_SECTION_COUNT                    256

/* 句柄常量 */
#define CRUST_INVALID_SECTION_HANDLE       0xFFFFFFFF
#define CRUST_INVALID_COLUMN_HANDLE        0xFFFFFFFF

/**
 * Crust API - FFM 导出接口声明
 *
 * 这些是给 Java 通过 FFM 调用的 C 接口
 */

// 注意: crust_memory_layout.h 的常量已在 generate_c_header.py 的 CORE_CONSTANTS 中定义
// 因此不在此处 include，避免 jextract 重复定义问题

  // ============================================================================
  // 日志系统
  // ============================================================================

  /**
   * 日志级别
   */
  typedef enum
  {
    CRUST_LOG_DEBUG = 0, // 调试信息
    CRUST_LOG_INFO = 1,  // 一般信息
    CRUST_LOG_WARN = 2,  // 警告
    CRUST_LOG_ERROR = 3  // 错误
  } CrustLogLevel;

  /**
   * 日志回调函数类型
   *
   * @param level 日志级别
   * @param category 日志类别（如 "LightEngine", "Generator" 等）
   * @param message 日志消息
   */
  typedef void (*CrustLogCallback)(int level, const char *category, const char *message);

  /**
   * 设置日志回调函数
   *
   * @param callback 日志回调函数指针，NULL 表示禁用日志
   */
  CRUST_API void crust_setLogCallback(CrustLogCallback callback);

  /**
   * 设置日志级别（只输出大于等于此级别的日志）
   *
   * @param level 最小日志级别（0=DEBUG, 1=INFO, 2=WARN, 3=ERROR）
   */
  CRUST_API void crust_setLogLevel(int level);

  /**
   * 获取当前日志级别
   *
   * @return 当前日志级别
   */
  CRUST_API int crust_getLogLevel();

  /**
   * 手动输出日志（供测试使用）
   *
   * @param level 日志级别
   * @param category 日志类别
   * @param message 日志消息
   */
  CRUST_API void crust_log(int level, const char *category, const char *message);

  // ============================================================================
  // 世界管理
  // ============================================================================

  CRUST_API void *crust_createWorld(int worldId, int isClient);
  CRUST_API void crust_destroyWorld(int worldId);
  CRUST_API void crust_destroyAllWorlds();
  CRUST_API void *crust_getWorld(int worldId);
  CRUST_API int crust_getWorldCount();

  // ============================================================================
  // IPC 服务（独立线程模式）
  // ============================================================================

  /**
   * 启动 IPC 服务后台线程
   * 线程会自动处理来自 GUI 的请求，不阻塞游戏主循环
   *
   * @param worldId 初始活动世界 ID (-1 表示无世界)
   * @return 1 成功，0 失败
   */
  CRUST_API int crust_startIpcService(int worldId);

  /**
   * 停止 IPC 服务后台线程
   * @return 1 成功
   */
  CRUST_API int crust_stopIpcService();

  /**
   * 设置 IPC 服务的活动世界
   * 当切换世界时调用，线程安全
   *
   * @param worldId 世界 ID (-1 表示无世界)
   * @return 1 成功
   */
  CRUST_API int crust_setIpcActiveWorld(int worldId);

  /**
   * 检查 IPC 服务是否运行中
   * @return 1 运行中，0 未运行
   */
  CRUST_API int crust_isIpcServiceRunning();

  // ============================================================================
  // DensityIR 初始化
  // ============================================================================

  // ============================================================================
  // DensityFunction IR 初始化 (统一接口)
  // ============================================================================

  /**
   * 所有 DensityFunction IR 类型
   *
   * 与内部 WorldGeneratorIRType 一一对应:
   * - 0-6:   2D 噪声 (VE 阶段 Cache2DGrid)
   * - 7:     表面高度 (2D)
   * - 8-9:   Aquifer 核心 (VE 阶段计算)
   * - 10-11: Aquifer 扩展 (Phase 3 编译)
   * - 12-14: OreVein (Phase 3 编译)
   * - 15:    FinalDensity (Phase 2 主密度函数)
   * - 16:    Depth (Aquifer 3D Climate)
   */
  typedef enum
  {
    CRUST_IR_TEMPERATURE = 0,                  ///< 温度 (2D)
    CRUST_IR_HUMIDITY = 1,                     ///< 湿度/vegetation (2D)
    CRUST_IR_CONTINENTALNESS = 2,              ///< 大陆性 (2D)
    CRUST_IR_EROSION = 3,                      ///< 侵蚀 (2D)
    CRUST_IR_RIDGES = 4,                       ///< 山脊 (2D)
    CRUST_IR_SHIFT_X = 5,                      ///< 偏移 X (2D)
    CRUST_IR_SHIFT_Z = 6,                      ///< 偏移 Z (2D)
    CRUST_IR_PRELIMINARY_SURFACE_LEVEL = 7,    ///< 精确表面高度 (2D)
    CRUST_IR_LAVA_NOISE = 8,                   ///< 熔岩噪声 (Aquifer)
    CRUST_IR_FLOODEDNESS = 9,                  ///< 淹没度 (Aquifer)
    CRUST_IR_BARRIER_NOISE = 10,               ///< Aquifer 边界噪声
    CRUST_IR_FLUID_SPREAD = 11,                ///< 水位扩散噪声
    CRUST_IR_VEIN_TOGGLE = 12,                 ///< 矿脉开关
    CRUST_IR_VEIN_RIDGED = 13,                 ///< 矿脉脊状噪声
    CRUST_IR_VEIN_GAP = 14,                    ///< 矿脉间隙噪声
    CRUST_IR_FINAL_DENSITY = 15,               ///< 最终密度函数
    CRUST_IR_DEPTH = 16,                       ///< Depth (Aquifer 3D)
    CRUST_IR_COUNT = 17,                       ///< IR 总数
    CRUST_IR_2D_COUNT = 7                      ///< 2D 噪声数量
  } CrustIRType;

  /**
   * 初始化指定类型的 DensityFunction IR
   *
   * 当所有必要 IR (核心 0-9 + FinalDensity) 就绪时，自动初始化 WorldGenerator。
   *
   * @param worldId 世界 ID
   * @param irType IR 类型 (CRUST_IR_*)
   * @param irData 序列化的 DensityIR 二进制数据
   * @param irSize IR 数据大小（字节）
   * @return 1 成功，0 失败
   */
  CRUST_API int crust_initIR(int worldId, CrustIRType irType,
                             const uint8_t *irData, size_t irSize);

  /**
   * 检查指定类型的 IR 是否已初始化
   *
   * @param worldId 世界 ID
   * @param irType IR 类型 (CRUST_IR_*)
   * @return 1 已初始化，0 未初始化
   */
  CRUST_API int crust_isIRInitialized(int worldId, CrustIRType irType);

  /**
   * 检查所有 IR 是否已初始化 (VE 0-14 + FinalDensity + Depth)
   *
   * @param worldId 世界 ID
   * @return 1 所有已初始化，0 有未初始化的
   */
  CRUST_API int crust_isAllCoreIRInitialized(int worldId);

  // ============================================================================
  // WorldGenerator 配置 (种子、方块ID、群系树)
  // ============================================================================

  /**
   * 设置世界种子
   *
   * @param worldId 世界 ID
   * @param seed 世界种子值
   */
  CRUST_API void crust_setWorldSeed(int worldId, int64_t seed);

  /**
   * 设置 Aquifer positionalRandomFactory 种子
   *
   * @param worldId 世界 ID
   * @param loX, loY, hiX, hiY 种子值 (来自 Java RandomState)
   */
  CRUST_API void crust_setAquiferSeeds(int worldId, uint32_t loX, uint32_t loY,
                                       uint32_t hiX, uint32_t hiY);

  /**
   * 设置 OreVein positionalRandomFactory 种子
   *
   * @param worldId 世界 ID
   * @param loX, loY, hiX, hiY 种子值 (来自 Java RandomState)
   */
  CRUST_API void crust_setOreVeinSeeds(int worldId, uint32_t loX, uint32_t loY,
                                       uint32_t hiX, uint32_t hiY);

  /**
   * 设置方块 ID 映射
   *
   * @param worldId 世界 ID
   * @param air, stone, bedrock, water, lava, deepslate 基本方块 ID
   * @param copperOre, rawCopperBlock, granite 铜矿脉相关方块 ID
   * @param deepslateIronOre, rawIronBlock, tuff 铁矿脉相关方块 ID
   */
  CRUST_API void crust_setBlockIds(int worldId,
                                   uint16_t air, uint16_t stone, uint16_t bedrock,
                                   uint16_t water, uint16_t lava, uint16_t deepslate,
                                   uint16_t copperOre, uint16_t rawCopperBlock, uint16_t granite,
                                   uint16_t deepslateIronOre, uint16_t rawIronBlock, uint16_t tuff);

  /**
   * 设置群系搜索树
   *
   * @param worldId 世界 ID
   * @param data BiomeEntry 数组的二进制数据 (每个 BiomeEntry 112 字节)
   * @param size 数据大小 (字节)
   * @param count BiomeEntry 数量
   * @return 1 成功，0 失败
   */
  CRUST_API int crust_setBiomeSearchTree(int worldId, const uint8_t *data,
                                         size_t size, uint32_t count);

  // ============================================================================
  // 方块操作 (已弃用 - 使用 Direct API)
  // ============================================================================

  /** @deprecated 使用 crust_getBlockDirect 替代 */
  CRUST_API uint16_t crust_getBlock(int worldId, int x, int y, int z);
  /** @deprecated 使用 crust_setBlockDirect 替代 */
  CRUST_API void crust_setBlock(int worldId, int x, int y, int z, uint16_t blockId);
  /** @deprecated 使用 Direct API 替代 */
  CRUST_API void crust_getBlocksBulk(int worldId, int64_t *positions, int count, uint16_t *outBlocks);
  /** @deprecated 使用 Direct API 替代 */
  CRUST_API void crust_setBlocksBulk(int worldId, int64_t *positions, uint16_t *blockIds, int count);

  // ============================================================================
  // Chunk 生命周期管理
  // ============================================================================

  /**
   * 卸载整个 Chunk（释放 ChunkColumn 及其所有 Section）
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   */
  CRUST_API void crust_unloadChunk(int worldId, int cx, int cz);

  /**
   * 保存并卸载整个 Chunk
   *
   * 在卸载之前先保存脏数据，确保数据不丢失。
   * 这是推荐的卸载方式，比分开调用 saveChunk + unloadChunk 更高效。
   *
   * @param managerId RegionManager ID
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   */
  CRUST_API void crust_saveAndUnloadChunk(int managerId, int worldId, int cx, int cz);

  // ChunkColumn 直接内存访问 API (FFM 优化，用于 Java 调度器)
  /**
   * 获取 ChunkColumn 对象的内存地址
   * Java 调度器可通过 FFM 直接读取 sectionStatus_[256] 缓存数组
   */
  CRUST_API uint64_t crust_getChunkColumnAddress(int worldId, int chunkX, int chunkZ);
  /** 获取或创建 ChunkColumn 对象的内存地址 */
  CRUST_API uint64_t crust_getOrCreateChunkColumnAddress(int worldId, int chunkX, int chunkZ);

  // ============================================================================
  // ChunkColumn 直接访问 API (Per-World 架构)
  //
  // 以下 API 通过 Column 指针直接访问 Section，无需 worldId 查询。
  // Column 持有 World* 引用，可自动访问对应的 Per-World 池。
  // ============================================================================

  // ----------------------------------------------------------------------------
  // Section 访问
  // ----------------------------------------------------------------------------

  /** 通过 Column 获取 Section 指针 */
  CRUST_API void *crust_getColumnSection(void *columnPtr, int sectionY);

  /** 通过 Column 检查 Section 是否存在 */
  CRUST_API int crust_columnHasSection(void *columnPtr, int sectionY);

  /** 通过 Column 获取 Section 数量 */
  CRUST_API int crust_getColumnSectionCountDirect(void *columnPtr);

  // ----------------------------------------------------------------------------
  // Section 计数器
  // ----------------------------------------------------------------------------

  /** 通过 Column 获取 Section 非空方块计数 */
  CRUST_API uint16_t crust_getColumnSectionNonEmptyCount(void *columnPtr, int sectionY);

  /** 通过 Column 获取 Section 随机刻方块计数 */
  CRUST_API uint16_t crust_getColumnSectionTickingCount(void *columnPtr, int sectionY);

  /** 通过 Column 获取 Section 流体计数 */
  CRUST_API uint16_t crust_getColumnSectionFluidCount(void *columnPtr, int sectionY);

  // ----------------------------------------------------------------------------
  // Section 状态
  // ----------------------------------------------------------------------------

  /** 通过 Column 检查 Section 是否未保存 */
  CRUST_API int crust_isColumnSectionUnsaved(void *columnPtr, int sectionY);

  /** 通过 Column 检查 Section 是否已完成生成 */
  CRUST_API int crust_isColumnSectionCompleted(void *columnPtr, int sectionY);

  /** 通过 Column 标记 Section 生成完成 */
  CRUST_API void crust_markColumnSectionCompleted(void *columnPtr, int sectionY);

  /** 通过 Column 检查 Section 是否是单一方块填充 */
  CRUST_API int crust_isColumnSectionUniform(void *columnPtr, int sectionY);

  /** 通过 Column 更新 Section 非空状态 */
  CRUST_API void crust_updateColumnSectionStatus(void *columnPtr, int sectionY, int isEmpty);

  /**
   * 重新扫描 Column 中所有已膨胀 Section 的方块计数器 (LODHeader)
   *
   * 遍历所有 Section，对已 INFLATED 的调用 computeLODFromBlocks()。
   * 用于 bulkMode 结束后（FEATURES 入口）一次性修正跳过的计数器。
   * 同时同步 ChunkColumn 的 nonEmptyMask。
   *
   * @param columnPtr ChunkColumn* 指针
   */
  CRUST_API void crust_rescanColumnCounters(void *columnPtr);

  // ----------------------------------------------------------------------------
  // Section 数据访问
  // ----------------------------------------------------------------------------

  /** 通过 Column 获取 Section 数据指针（自动 inflate） */
  CRUST_API void *crust_inflateColumnSection(void *columnPtr, int sectionY);

  /** 通过 Column 获取 Section 数据指针（不 inflate） */
  CRUST_API void *crust_getColumnSectionData(void *columnPtr, int sectionY);

  /** 通过 Column 获取方块 */
  CRUST_API uint16_t crust_getColumnBlock(void *columnPtr, int sectionY, int x, int y, int z);

  /** 通过 Column 设置方块 */
  CRUST_API int crust_setColumnBlock(void *columnPtr, int sectionY, int x, int y, int z, uint16_t blockId);

  /** 通过 Column 填充 Section */
  CRUST_API int crust_fillColumnSection(void *columnPtr, int sectionY, uint16_t blockId);

  // ----------------------------------------------------------------------------
  // Section 光照数据
  // ----------------------------------------------------------------------------

  /** 通过 Column 获取 Section 方块光照指针 */
  CRUST_API void *crust_getColumnSectionBlockLightPtr(void *columnPtr, int sectionY);

  /** 通过 Column 获取 Section 天空光照指针 */
  CRUST_API void *crust_getColumnSectionSkyLightPtr(void *columnPtr, int sectionY);

  /** 通过 Column 设置 Section 方块光照数据 */
  CRUST_API int crust_setColumnSectionBlockLight(void *columnPtr, int sectionY, const void *data);

  /** 通过 Column 设置 Section 天空光照数据 */
  CRUST_API int crust_setColumnSectionSkyLight(void *columnPtr, int sectionY, const void *data);

  // ----------------------------------------------------------------------------
  // Phase A 元数据
  // ----------------------------------------------------------------------------

  /** 通过 Column 设置表面 Section Y */
  CRUST_API void crust_setColumnSurfaceSectionY(void *columnPtr, int localX, int localZ, int8_t sectionY);

  /** 通过 Column 获取表面 Section Y */
  CRUST_API int8_t crust_getColumnSurfaceSectionY(void *columnPtr, int localX, int localZ);

  /** 通过 Column 获取表面 Section Y 数组指针 */
  CRUST_API int8_t *crust_getColumnSurfaceSectionYArray(void *columnPtr);

  /** 通过 Column 设置 Section 需要生成 */
  CRUST_API void crust_setColumnSectionNeedsGeneration(void *columnPtr, int sectionY, int needsGeneration);

  /** 通过 Column 检查 Section 是否需要生成 */
  CRUST_API int crust_columnSectionNeedsGeneration(void *columnPtr, int sectionY);

  // ----------------------------------------------------------------------------
  // Section 计数器与状态 (Column-based)
  // ----------------------------------------------------------------------------

  /**
   * 通过 Column 增量更新计数器并同步 nonEmptyMask
   *
   * 一次调用完成：
   * 1. 更新 Section 的 LODHeader 计数器
   * 2. 同步 ChunkColumn 的 nonEmptyMask_
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param oldId 旧方块状态 ID
   * @param newId 新方块状态 ID
   */
  CRUST_API void crust_updateColumnCountersAndMask(void *columnPtr, int sectionY,
                                                   uint16_t oldId, uint16_t newId);

  /**
   * 通过 Column 获取 Uniform Section 的统一光照值
   * 仅对 Uniform Section 有效
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param outBlockLight 输出方块光 (0-15)
   * @param outSkyLight 输出天空光 (0-15)
   * @return 1 = 成功, 0 = 失败 (非 Uniform 或不存在)
   */
  CRUST_API int crust_getColumnUniformLight(void *columnPtr, int sectionY,
                                            uint8_t *outBlockLight, uint8_t *outSkyLight);

  // ============================================================================
  // Chunk 批量操作 API (用于 Java LevelChunk 生命周期绑定)
  // ============================================================================

  /**
   * 确保 Column 存在，并返回所有 Section 指针
   *
   * 此 API 用于 LevelChunk 构造时批量获取 Section 指针：
   * 1. 如果 Column 不存在，创建新的 Column
   * 2. 尝试从 LMDB 加载数据（如果有 RegionManager）
   * 3. 为每个 sectionY 创建 Section（如果不存在）
   * 4. 返回所有 Section 的指针数组
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @param minSectionY 最小 Section Y（包含）
   * @param sectionCount Section 数量
   * @param outSectionPtrs 输出数组 (Section*[sectionCount])
   * @return 1 = 成功（数据从 LMDB 加载），0 = 成功（新区块），-1 = 失败
   */
  CRUST_API int crust_ensureColumnAndGetSections(
      int worldId, int cx, int cz,
      int minSectionY, int sectionCount,
      void **outSectionPtrs);

  // ============================================================================
  // Section 指针直接访问 API (无需 worldId)
  // 这些 API 只需要 Section 指针，用于读取计数器等元数据
  // ============================================================================

  /**
   * 通过 Section 指针获取非空方块计数
   * @param section Section 指针
   * @return 非空方块数量
   */
  CRUST_API uint16_t crust_getNonEmptyCountDirect(void *section);

  /**
   * 通过 Section 指针获取随机刻方块计数
   * @param section Section 指针
   * @return 随机刻方块数量
   */
  CRUST_API uint16_t crust_getTickingCountDirect(void *section);

  /**
   * 通过 Section 指针获取流体计数
   * @param section Section 指针
   * @return 流体数量
   */
  CRUST_API uint16_t crust_getFluidCountDirect(void *section);

  // ============================================================================
  // Chunk Unsaved 标志管理 (与 Java ChunkAccess.unsaved 同步)
  // ============================================================================

  /**
   * 检查 Chunk 是否有任何 Section 需要保存
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @return 1 = 有未保存数据，0 = 无
   */
  CRUST_API int crust_chunkHasUnsavedSections(int worldId, int cx, int cz);

  /**
   * 清除 Chunk 所有 Section 的 unsaved 标志
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   */
  CRUST_API void crust_clearChunkUnsavedFlags(int worldId, int cx, int cz);

  /**
   * 标记 Chunk 已修改
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   */
  CRUST_API void crust_markChunkUnsaved(int worldId, int cx, int cz);

  // ============================================================================
  // Section Handle 管理 (安全指针替代)
  //
  // 注意: crust_getSectionHandle(worldId, ...) 已废弃
  // 请使用 crust_getColumnSection(columnPtr, sectionY) 替代
  // ============================================================================

  /**
   * 检查句柄是否有效
   * @param handle Section 句柄
   * @return 1 = 有效，0 = 无效
   */
  CRUST_API int crust_isHandleValid(int handle);

  /**
   * 通过句柄读取方块
   * @param handle Section 句柄
   * @param x 局部 X (0-15)
   * @param y 局部 Y (0-15)
   * @param z 局部 Z (0-15)
   * @return BlockState ID
   */
  CRUST_API uint16_t crust_getBlockByHandle(int handle, int x, int y, int z);

  /**
   * 通过句柄写入方块
   * @param handle Section 句柄
   * @param x 局部 X (0-15)
   * @param y 局部 Y (0-15)
   * @param z 局部 Z (0-15)
   * @param blockId BlockState ID
   */
  CRUST_API void crust_setBlockByHandle(int handle, int x, int y, int z, uint16_t blockId);

  /**
   * 释放句柄
   * @param handle Section 句柄
   */
  CRUST_API void crust_releaseHandle(int handle);

  // ============================================================================
  // Section 数据打包 (用于 Java PalettedContainer 同步)
  // ============================================================================

  /**
   * 打包后的 Section 数据结构
   * 用于一次性同步到 Java 的 PalettedContainer
   */
  typedef struct
  {
    uint16_t *paletteIds; // 调色盘中的 BlockState ID 数组
    int paletteSize;      // 调色盘大小 (唯一方块数)
    int bitsPerEntry;     // 每个条目的位数
    int64_t *packedData;  // 压缩后的方块数据 (long 数组)
    int packedDataLength; // packedData 数组长度
  } CrustPackedSection;

  /**
   * 打包 Section 数据
   * @param handle Section 句柄
   * @param outPacked 输出的打包数据
   * @return 1 = 成功，0 = 失败
   */
  CRUST_API int crust_packSection(int handle, CrustPackedSection *outPacked);

  /**
   * 释放打包数据
   * @param packed 打包数据指针
   */
  CRUST_API void crust_freePackedSection(CrustPackedSection *packed);

  /**
   * 批量读取 Section 原始数据
   * @param handle Section 句柄
   * @param outData 输出缓冲区 (4096 个 uint16_t)
   * @return 1 = 成功，0 = 失败
   */
  CRUST_API int crust_getRawSectionData(int handle, uint16_t *outData);

  // ============================================================================
  // ChunkColumn 管理
  // ============================================================================

  /**
   * 获取 ChunkColumn 的最高非空 Section Y
   * @param worldId 世界 ID
   * @param cx 区块 X 坐标
   * @param cz 区块 Z 坐标
   * @return 最高非空 Section Y，全空返回 -1025
   */
  CRUST_API int crust_getColumnHighestSection(int worldId, int cx, int cz);

  /**
   * 获取 ChunkColumn 的最低非空 Section Y
   * @param worldId 世界 ID
   * @param cx 区块 X 坐标
   * @param cz 区块 Z 坐标
   * @return 最低非空 Section Y，全空返回 1024
   */
  CRUST_API int crust_getColumnLowestSection(int worldId, int cx, int cz);

  /**
   * 获取 ChunkColumn 的 Section 数量
   * @param worldId 世界 ID
   * @param cx 区块 X 坐标
   * @param cz 区块 Z 坐标
   * @return Section 数量
   */
  CRUST_API int crust_getColumnSectionCount(int worldId, int cx, int cz);

  /**
   * 检查 ChunkColumn 是否存在
   * @param worldId 世界 ID
   * @param cx 区块 X 坐标
   * @param cz 区块 Z 坐标
   * @return 1 = 存在，0 = 不存在
   */
  CRUST_API int crust_hasColumn(int worldId, int cx, int cz);

// ============================================================================
// 高度图 (Heightmap System)
// ============================================================================

/**
 * 高度图类型常量 (对应 Java Heightmap.Types)
 */
#define HEIGHTMAP_WORLD_SURFACE 0
#define HEIGHTMAP_MOTION_BLOCKING 1
#define HEIGHTMAP_OCEAN_FLOOR 2
#define HEIGHTMAP_MOTION_BLOCKING_NO_LEAVES 3

  /**
   * 获取指定位置的高度
   * @param worldId 世界 ID
   * @param x 世界 X 坐标
   * @param z 世界 Z 坐标
   * @param type 高度图类型 (HEIGHTMAP_* 常量)
   * @return 第一个不透明方块上方的 Y 坐标
   */
  CRUST_API int crust_getHeight(int worldId, int x, int z, int type);

  /**
   * 获取区块高度图数组的内存指针
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   * @param type 高度图类型 (HEIGHTMAP_* 常量)
   * @return 高度图数组指针 (int16_t[256])，不存在返回 nullptr
   */
  CRUST_API int16_t *crust_getHeightmapPtr(int worldId, int chunkX, int chunkZ, int type);

  /**
   * 获取区块全部高度图数据的内存指针
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   * @return 高度图数据指针 (int16_t[1024] = 4类型×256，共2048字节)，不存在返回 nullptr
   *
   * 内存布局 (2048 字节):
   *   [0x000-0x1FF] WORLD_SURFACE (256 × int16_t)
   *   [0x200-0x3FF] MOTION_BLOCKING (256 × int16_t)
   *   [0x400-0x5FF] OCEAN_FLOOR (256 × int16_t)
   *   [0x600-0x7FF] MOTION_BLOCKING_NO_LEAVES (256 × int16_t)
   */
  CRUST_API int16_t *crust_getHeightmapDataPtr(int worldId, int chunkX, int chunkZ);

  /**
   * 更新单点高度 (setBlock 时调用)
   * @param worldId 世界 ID
   * @param x 世界 X 坐标
   * @param y 世界 Y 坐标
   * @param z 世界 Z 坐标
   * @param blockId 新方块 ID
   */
  CRUST_API void crust_updateHeight(int worldId, int x, int y, int z, uint16_t blockId);

  /**
   * 重新计算区块的所有高度图 (生成/装饰完成后调用)
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   */
  CRUST_API void crust_recalculateHeightmap(int worldId, int chunkX, int chunkZ);

  /**
   * 设置区块高度图原始数据 (从存档加载时)
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   * @param type 高度图类型
   * @param data 高度值数组 (int16_t[256])
   */
  CRUST_API void crust_setHeightmapData(int worldId, int chunkX, int chunkZ, int type, const int16_t *data);

  /**
   * 获取区块高度图原始数据 (保存存档时)
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   * @param type 高度图类型
   * @param outData 输出数组 (int16_t[256])
   * @return 1 = 成功，0 = 区块不存在
   */
  CRUST_API int crust_getHeightmapData(int worldId, int chunkX, int chunkZ, int type, int16_t *outData);

  // ============================================================================
  // 同步 (服务端) - 基于句柄的 API
  // ============================================================================

  /**
   * DirtyType 枚举值 (与 DirtyType.h 对应)
   * 0 = UNSAVED - 需要保存
   *
   * 注意: LIGHT_AFFECTED 现在使用独立的临时状态 API (crust_getLightAffectedSections)
   */

  // ============================================================================
  // 内存统计
  // ============================================================================

  CRUST_API int64_t crust_getMemoryUsage(int worldId);

  // ============================================================================
  // 版本信息
  // ============================================================================

  CRUST_API int crust_getVersion();
  CRUST_API const char *crust_getVersionString();

  // ============================================================================
  // 生成器管理
  // ============================================================================

  /**
   * 为世界设置超平坦生成器
   * @param worldId 世界 ID
   * @param layerBlockIds 每层的方块 ID 数组（从下到上）
   * @param layerHeights 每层的厚度数组
   * @param layerCount 层数
   * @param baseY 生成起始 Y 坐标
   * @return 成功返回 1，失败返回 0
   */
  CRUST_API int crust_setFlatGenerator(int worldId, uint16_t *layerBlockIds,
                                       int *layerHeights, int layerCount, int baseY);

  /**
   * 生成 Section
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   * @param sectionY Section Y 索引
   * @param seed 世界种子
   * @return 生成的方块数量，失败返回 -1
   */
  CRUST_API int crust_generateSection(int worldId, int chunkX, int chunkZ,
                                      int sectionY, int64_t seed);

  /**
   * 生成整个区块的所有 Section
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   * @param seed 世界种子
   * @param minSectionY 最小 Section Y
   * @param maxSectionY 最大 Section Y
   * @return 生成的方块数量，失败返回 -1
   */
  CRUST_API int crust_generateChunk(int worldId, int chunkX, int chunkZ,
                                    int64_t seed, int minSectionY, int maxSectionY);

  /**
   * 移除世界的生成器
   */
  CRUST_API void crust_removeGenerator(int worldId);

  // ============================================================================
  // 方块属性注册 (BlockStateRegistry)
  // ============================================================================

  /**
   * 初始化方块状态注册表
   * @param maxStateId 最大方块状态 ID（通常约 26000+）
   */
  CRUST_API void crust_initBlockStateRegistry(int maxStateId);

  /**
   * 设置方块状态属性标志
   * @param stateId 方块状态 ID
   * @param flags 属性位掩码:
   *              0x01 = IsEmpty (空气)
   *              0x02 = IsRandomlyTicking (需要随机刻)
   *              0x04 = HasFluid (包含流体)
   *              0x08 = IsTransparent (透明)
   */
  CRUST_API void crust_setBlockFlags(uint16_t stateId, uint8_t flags);

  /**
   * 批量设置方块状态属性（性能优化）
   * @param stateIds 方块状态 ID 数组
   * @param flags 对应的属性标志数组
   * @param count 数组长度
   */
  CRUST_API void crust_setBlockFlagsBulk(uint16_t *stateIds, uint8_t *flags, int count);

  /**
   * 设置方块光照属性 (发光度和不透明度)
   * @param stateId 方块状态 ID
   * @param emission 发光等级 (0-15, 0=不发光)
   * @param opacity 不透明度 (0-15, 0=完全透明, 15=完全不透明)
   */
  CRUST_API void crust_setBlockLightProperties(uint16_t stateId, uint8_t emission, uint8_t opacity);

  /**
   * 批量设置方块光照属性（性能优化）
   * @param stateIds 方块状态 ID 数组
   * @param emissions 对应的发光等级数组
   * @param opacities 对应的不透明度数组
   * @param count 数组长度
   */
  CRUST_API void crust_setBlockLightPropertiesBulk(uint16_t *stateIds, uint8_t *emissions,
                                                   uint8_t *opacities, int count);

  /**
   * 设置方块面遮挡属性 (VoxelShape 优化)
   * 用于处理楼梯、台阶等非完整方块的光照遮挡
   * @param stateId 方块状态 ID
   * @param faceOcclusion 6位面遮挡掩码 (bit0=-Y, bit1=+Y, bit2=-Z, bit3=+Z, bit4=-X, bit5=+X)
   */
  CRUST_API void crust_setBlockFaceOcclusion(uint16_t stateId, uint8_t faceOcclusion);

  /**
   * 批量设置方块面遮挡属性
   * @param stateIds 方块状态 ID 数组
   * @param faceOcclusions 对应的面遮挡掩码数组
   * @param count 数组长度
   */
  CRUST_API void crust_setBlockFaceOcclusionBulk(uint16_t *stateIds, uint8_t *faceOcclusions, int count);

  /**
   * 设置方块地图颜色 ID
   * 用于 2D 地图渲染（如 JourneyMap 风格）
   * @param stateId 方块状态 ID
   * @param colorId 地图颜色 ID (0-63, 对应 Minecraft MapColor.id)
   */
  CRUST_API void crust_setBlockMapColor(uint16_t stateId, uint8_t colorId);

  /**
   * 批量设置方块地图颜色 ID
   * @param stateIds 方块状态 ID 数组
   * @param colorIds 对应的地图颜色 ID 数组
   * @param count 数组长度
   */
  CRUST_API void crust_setBlockMapColorBulk(uint16_t *stateIds, uint8_t *colorIds, int count);

  // ============================================================================
  // 光照引擎 API
  // ============================================================================

  /**
   * 检查方块变化并加入光照更新队列
   * @param worldId 世界 ID
   * @param x, y, z 方块坐标
   * @param oldBlockId 旧方块 ID
   * @param newBlockId 新方块 ID
   */
  CRUST_API void crust_checkBlockLight(int worldId, int x, int y, int z,
                                       uint16_t oldBlockId, uint16_t newBlockId);

  /**
   * 批量执行光照更新
   * @param worldId 世界 ID
   * @param maxUpdates 最大更新数量 (0 = 无限制)
   * @return 实际更新的方块数量
   */
  CRUST_API int crust_runLightUpdates(int worldId, int maxUpdates);

  /**
   * 检查是否有待处理的光照更新
   * @param worldId 世界 ID
   * @return 1 = 有待处理更新, 0 = 无更新
   */
  CRUST_API int crust_hasLightWork(int worldId);

  /**
   * 获取光照更新影响的 Section 列表（消耗性）
   * 类似原版的 sectionsAffectedByLightUpdates
   * @param worldId 世界 ID
   * @param outPositions 输出数组（Minecraft SectionPos.asLong 格式）
   * @param maxCount 最大数量
   * @return 实际数量
   */
  CRUST_API int crust_getLightAffectedSections(int worldId, int64_t *outPositions, int maxCount);

  /**
   * 更新 Section 的空状态（用于光照优化）
   * @param worldId 世界 ID
   * @param sx, sy, sz Section 坐标
   * @param isEmpty 1 = 空, 0 = 非空
   */
  CRUST_API void crust_updateSectionStatus(int worldId, int sx, int sy, int sz, int isEmpty);

  /**
   * 检查区块边界光照一致性
   * 当区块加载后调用，确保与相邻区块光照一致
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   */
  CRUST_API void crust_checkChunkEdges(int worldId, int chunkX, int chunkZ);

  /**
   * 获取方块光照等级
   * @param worldId 世界 ID
   * @param x, y, z 方块坐标
   * @return 方块光照等级 (0-15)
   */
  CRUST_API uint8_t crust_getBlockLight(int worldId, int x, int y, int z);

  /**
   * 获取天空光照等级
   * @param worldId 世界 ID
   * @param x, y, z 方块坐标
   * @return 天空光照等级 (0-15)
   */
  CRUST_API uint8_t crust_getSkyLight(int worldId, int x, int y, int z);

  /**
   * 初始化区块的天空光
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   */
  CRUST_API void crust_initializeSkyLight(int worldId, int chunkX, int chunkZ);

  /**
   * 完整初始化区块光照（装饰生成后调用）
   *
   * 执行顺序：
   * 1. 扫描所有光源方块（熔岩、发光方块等）加入 BFS 队列
   * 2. 使用高度图 + bitmask 快速初始化天空光（仅表面以上）
   *
   * 调用时机：ChunkStatus.INITIALIZE_LIGHT
   *
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   */
  CRUST_API void crust_initializeChunkLight(int worldId, int chunkX, int chunkZ);

  /**
   * 传播区块光照（初始化之后调用）
   *
   * 执行顺序：
   * 1. 运行所有待处理的光照 BFS 传播
   * 2. 检查区块边界与邻居的光照一致性
   * 3. 再次传播处理边界差异（洞穴入口光照）
   *
   * 调用时机：ChunkStatus.LIGHT
   *
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   */
  CRUST_API void crust_propagateChunkLight(int worldId, int chunkX, int chunkZ);

  /**
   * 完整的区块光照初始化（ScalableLux方式）
   *
   * 流程：
   * 1. 清零该区块所有 Section 的光照数据
   * 2. 扫描所有光源方块加入 BFS 队列
   * 3. 初始化天空光
   * 4. 传播光照 (BFS)
   * 5. 检查边界一致性并再次传播
   *
   * 调用时机：ChunkStatus.LIGHT (当区块未点亮时)
   *
   * @param worldId 世界 ID
   * @param chunkX 区块 X 坐标
   * @param chunkZ 区块 Z 坐标
   */
  CRUST_API void crust_lightChunk(int worldId, int chunkX, int chunkZ);

  /**
   * 批量并行初始化多个区块的光照
   *
   * 使用 9色棋盘格分批确保同批次区块 BFS 写区域不重叠，
   * 通过 ServiceScheduler 并行执行（需先调用 crust_schedulerStart）。
   *
   * @param worldId 世界 ID
   * @param chunkCoords 交错的区块坐标数组 [x0,z0, x1,z1, ...]
   * @param count 区块数量
   */
  CRUST_API void crust_lightChunkBatch(int worldId, const int *chunkCoords,
                                        int count);

  // ============================================================================
  // 光照数据零拷贝访问 (FFM 直接读取 C++ 内存)
  //
  // 注意: 以下旧版 worldId API 已废弃，请使用 Column-based API 替代:
  //   crust_getSectionBlockLightPtr -> crust_getColumnSectionBlockLightPtr
  //   crust_getSectionSkyLightPtr   -> crust_getColumnSectionSkyLightPtr
  //   crust_setSectionBlockLight    -> crust_setColumnSectionBlockLight
  //   crust_setSectionSkyLight      -> crust_setColumnSectionSkyLight
  //   crust_getSectionDataPtr       -> crust_getColumnSectionData / crust_inflateColumnSection
  //   crust_isSectionUniform        -> crust_isColumnSectionUniform
  //   crust_getUniformLight         -> crust_getColumnUniformLight
  // ============================================================================

  /**
   * 调试用: 输出 Section 光照数据到日志
   *
   * @param worldId 世界 ID
   * @param sx, sy, sz Section 坐标
   */
  CRUST_API void crust_debugSectionLight(int worldId, int sx, int sy, int sz);

  // ============================================================================
  // Section 计数器增量更新 (性能优化)
  //
  // 注意: 以下旧版 worldId API 已废弃，请使用 Column-based API 替代:
  //   crust_updateCountersIncremental -> 直接在 Section 指针上操作
  //   crust_syncNonEmptyMask          -> crust_updateColumnSectionStatus
  //   crust_updateCountersAndMask     -> crust_updateColumnCountersAndMask
  // ============================================================================

  /**
   * 增量更新 Section 计数器
   * 当方块从 oldId 变为 newId 时，根据属性变化更新计数器
   * 比完整的 setBlock 更轻量，适合 Java 侧已经写入内存后调用
   *
   * @param handle Section 句柄
   * @param oldId 旧方块状态 ID
   * @param newId 新方块状态 ID
   *
   * @deprecated 使用 crust_updateColumnCountersAndMask 来同时更新计数器和 nonEmptyMask
   */
  CRUST_API void crust_updateCountersIncremental(int handle, uint16_t oldId, uint16_t newId);

  // ============================================================================
  // Section 生成状态管理 (已移至 Java 侧)
  // ============================================================================
  //
  // 以下 API 已废弃，调度器完全在 Java 侧实现：
  // - Java 通过 FFM 直读 ChunkColumn.sectionStatus_[256] 缓存
  // - 依赖检查在 Java 的 SectionGenerationStatus.getDependencies() 中实现
  // - 状态更新通过 FFM 直写
  //
  // 废弃的 API (保留声明但不导出实现):
  // - crust_getSectionGenerationStatus
  // - crust_setSectionGenerationStatus
  // - crust_hasSectionReachedStatus
  // - crust_haveAllSectionsReachedStatus
  // - crust_getColumnMinGenerationStatus
  // - crust_canAdvanceToStatus
  // - crust_getDependencyRule
  // - crust_getAdvanceableSections
  // ============================================================================

  // ============================================================================
  // Phase A 元数据管理 (Section 粒度地形生成系统)
  // ============================================================================

  /**
   * 检查 ChunkColumn 是否已完成 Phase A 预计算
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @return 1 = 已计算，0 = 未计算
   */
  CRUST_API int crust_isPhaseAComputed(int worldId, int cx, int cz);

  /**
   * 设置指定列的表面 Section Y
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @param localX 局部 X [0-15]
   * @param localZ 局部 Z [0-15]
   * @param sectionY 表面所在的 Section Y [-128, 127]
   */
  CRUST_API void crust_setSurfaceSectionY(int worldId, int cx, int cz,
                                          int localX, int localZ, int8_t sectionY);

  /**
   * 获取指定列的表面 Section Y
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @param localX 局部 X [0-15]
   * @param localZ 局部 Z [0-15]
   * @return 表面所在的 Section Y，ChunkColumn 不存在返回 0
   */
  CRUST_API int8_t crust_getSurfaceSectionY(int worldId, int cx, int cz,
                                            int localX, int localZ);

  /**
   * 获取表面 Section Y 数组指针 (用于批量读写)
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @return 指向 int8_t[256] 数组的指针，ChunkColumn 不存在返回 nullptr
   */
  CRUST_API int8_t *crust_getSurfaceSectionYArray(int worldId, int cx, int cz);

  // ============================================================================
  // Section 生成状态管理 (worldId 版 API 已废弃)
  //
  // 请使用 Column-based API 替代:
  //   crust_setNeedsGeneration    -> crust_setColumnSectionNeedsGeneration
  //   crust_needsGeneration       -> crust_columnSectionNeedsGeneration
  //   crust_markSectionCompleted  -> crust_markColumnSectionCompleted
  //   crust_isSectionCompleted    -> crust_isColumnSectionCompleted
  // ============================================================================

  /**
   * 检查整列是否所有需要生成的 Section 都已完成
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   * @return 1 = 全部完成，0 = 有未完成的
   */
  CRUST_API int crust_isColumnFullyGenerated(int worldId, int cx, int cz);

  /**
   * 标记 Phase A 元数据计算完成
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   */
  CRUST_API void crust_setPhaseAComputed(int worldId, int cx, int cz);

  /**
   * 重置 ChunkColumn 的所有生成状态
   *
   * @param worldId 世界 ID
   * @param cx Chunk X 坐标
   * @param cz Chunk Z 坐标
   */
  CRUST_API void crust_resetGenerationState(int worldId, int cx, int cz);

  // ============================================================================
  // Section 3D 依赖检查 (已移至 Java 侧 - SectionGenerationStatus.getDependencies)
  // ============================================================================
  // 以下 API 已废弃：crust_canAdvanceToStatus, crust_getDependencyRule, crust_getAdvanceableSections
  // crust_updateCountersAndMask(worldId, ...) -> 请使用 crust_updateColumnCountersAndMask

  // ============================================================================
  // SectionData 访问
  // 注意：独立的 Section 分配/释放 API 已移除
  // crust_allocSection() 和 crust_freeSection() 已废弃。
  // Section 的管理现在通过 ChunkColumn 进行，以确保正确的 Per-World 池隔离。
  // ============================================================================

  /**
   * 获取 SectionData 中的方块数据指针
   * @param section SectionData 指针
   * @return 指向 blocks[4096] 数组的指针
   */
  CRUST_API uint16_t *crust_getSectionBlocks(void *section);

  /**
   * 获取 SectionData 中的方块光照指针
   * @param section SectionData 指针
   * @return 指向 block_light[2048] 数组的指针
   */
  CRUST_API uint8_t *crust_getSectionBlockLight(void *section);

  /**
   * 获取 SectionData 中的天空光照指针
   * @param section SectionData 指针
   * @return 指向 sky_light[2048] 数组的指针
   */
  CRUST_API uint8_t *crust_getSectionSkyLight(void *section);

  /**
   * 获取 SectionData 头部偏移量常量
   */
  CRUST_API int crust_getSectionHeaderSize();
  CRUST_API int crust_getSectionBlockDataOffset();
  CRUST_API int crust_getSectionBlockLightOffset();
  CRUST_API int crust_getSectionSkyLightOffset();
  CRUST_API int crust_getSectionTotalSize();

  // ============================================================================
  // [废弃] GlobalComplexDataStore API - 已被 UnifiedComplexData 替代
  // 现在应使用 Section 句柄的 unified_complex_id 来访问复杂数据
  // ============================================================================

  // [废弃] 使用 Section::getOrCreateBlockEntityData() 等替代
  // CRUST_API uint32_t crust_allocComplexData(uint8_t type);
  // CRUST_API void crust_freeComplexData(uint32_t id);
  // CRUST_API void crust_setSectionComplexId(void* section, uint32_t complexId);
  // CRUST_API uint32_t crust_getSectionComplexId(void* section);

  // ============================================================================
  // 乐观并发控制
  // ============================================================================

  /**
   * 开始写入 Section（版本号变为奇数）
   * @param section SectionData 指针
   */
  CRUST_API void crust_sectionBeginWrite(void *section);

  /**
   * 结束写入 Section（版本号变为偶数）
   * @param section SectionData 指针
   */
  CRUST_API void crust_sectionEndWrite(void *section);

  /**
   * 获取 Section 版本号
   * @param section SectionData 指针
   * @return 版本号（奇数=正在写入，偶数=稳定）
   */
  CRUST_API uint32_t crust_getSectionVersion(void *section);

  /**
   * 获取版本号偏移量（供 Java FFM 直接访问）
   */
  CRUST_API int crust_getSectionVersionOffset();

  // ============================================================================
  // Biome 访问
  // ============================================================================

  /**
   * 设置 Section 的主导 biome
   * @param section SectionData 指针
   * @param biomeId biome ID
   */
  CRUST_API void crust_setSectionDominantBiome(void *section, uint16_t biomeId);

  /**
   * 获取 Section 的主导 biome
   * @param section SectionData 指针
   * @return biome ID
   */
  CRUST_API uint16_t crust_getSectionDominantBiome(void *section);

  /**
   * 设置 Section 的 biome 调色板大小
   * @param section SectionData 指针
   * @param size 调色板大小（1=单一biome，可直接读dominant）
   */
  CRUST_API void crust_setSectionBiomePaletteSize(void *section, uint16_t size);

  /**
   * 获取 Biome 偏移量（供 Java FFM 直接访问）
   */
  CRUST_API int crust_getSectionDominantBiomeOffset();

  /**
   * 获取 Biome 数据区偏移量
   */
  CRUST_API int crust_getSectionBiomeDataOffset();

  /**
   * 获取 Section 内指定位置的 Biome
   * @param section SectionData 指针
   * @param localX, localY, localZ 4x4x4 网格内坐标 (0-3)
   * @return biome ID
   */
  CRUST_API uint16_t crust_getSectionBiome(void *section, int localX, int localY, int localZ);

  /**
   * 设置 Section 内指定位置的 Biome
   * @param section SectionData 指针
   * @param localX, localY, localZ 4x4x4 网格内坐标 (0-3)
   * @param biomeId biome ID
   */
  CRUST_API void crust_setSectionBiome(void *section, int localX, int localY, int localZ, uint16_t biomeId);

  /**
   * 用单一 biome 填充整个 Section
   * @param section SectionData 指针
   * @param biomeId biome ID
   */
  CRUST_API void crust_fillSectionBiome(void *section, uint16_t biomeId);

  /**
   * 检查 Section 是否只有一种 biome（用于快速路径优化）
   * @param section SectionData 指针
   * @return 1 = 单一 biome，0 = 多 biome
   */
  CRUST_API int crust_isSectionSingleBiome(void *section);

  /**
   * 获取 Section 的 biome 调色板大小
   * @param section SectionData 指针
   * @return 调色板大小 (1-16)
   */
  CRUST_API int crust_getSectionBiomePaletteSize(void *section);

  // ============================================================================
  // BlockEntity 复杂数据存储 (Column-based API)
  // 所有操作通过 ChunkColumn 指针进行，Column 内部持有 World 引用
  // ============================================================================

  /**
   * 获取或创建 Section 的复杂数据容器
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return complex_id，失败返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_getOrCreateComplexData(void *columnPtr, int sectionY);

  /**
   * 获取 Section 的 BlockEntity 数量
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return BlockEntity 数量
   */
  CRUST_API int crust_getBlockEntityCount(void *columnPtr, int sectionY);

  /**
   * 分配暂存区供 Java 直接写入 NBT
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param size 需要的字节数
   * @return 可写内存地址，失败返回 NULL
   */
  CRUST_API void *crust_allocBlockEntityScratchpad(void *columnPtr, int sectionY, int size);

  /**
   * 提交暂存区数据为 BlockEntity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param localX, localY, localZ Section 内坐标 (0-15)
   * @param actualSize 实际写入的 NBT 字节数
   * @return 1 = 成功，0 = 失败
   */
  CRUST_API int crust_commitBlockEntity(void *columnPtr, int sectionY,
                                        int localX, int localY, int localZ,
                                        int actualSize);

  /**
   * 直接设置 BlockEntity NBT 数据
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param localX, localY, localZ Section 内坐标 (0-15)
   * @param nbtData NBT 二进制数据
   * @param nbtSize NBT 数据大小
   * @return 1 = 成功，0 = 失败
   */
  CRUST_API int crust_setBlockEntityNbt(void *columnPtr, int sectionY,
                                        int localX, int localY, int localZ,
                                        const void *nbtData, int nbtSize);

  /**
   * 获取 BlockEntity NBT 数据
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param localX, localY, localZ Section 内坐标 (0-15)
   * @param outSize [out] 输出数据大小
   * @return NBT 数据指针，不存在返回 NULL
   * @warning 返回的指针可能在后续操作后失效，建议使用 crust_copyBlockEntityNbt
   */
  CRUST_API const void *crust_getBlockEntityNbt(void *columnPtr, int sectionY,
                                                int localX, int localY, int localZ,
                                                int *outSize);

  /**
   * 安全拷贝 BlockEntity NBT 数据到用户缓冲区
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param localX, localY, localZ Section 内坐标 (0-15)
   * @param outBuffer 用户提供的输出缓冲区
   * @param maxSize 缓冲区最大大小
   * @param outActualSize [out] 实际数据大小（即使缓冲区不够也会返回）
   * @return 1 = 成功拷贝，0 = 不存在或缓冲区太小
   */
  CRUST_API int crust_copyBlockEntityNbt(void *columnPtr, int sectionY,
                                         int localX, int localY, int localZ,
                                         void *outBuffer, int maxSize, int *outActualSize);

  /**
   * 移除 BlockEntity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 1 = 成功，0 = 不存在
   */
  CRUST_API int crust_removeBlockEntity(void *columnPtr, int sectionY,
                                        int localX, int localY, int localZ);

  /**
   * 检查是否存在 BlockEntity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 1 = 存在，0 = 不存在
   */
  CRUST_API int crust_hasBlockEntity(void *columnPtr, int sectionY,
                                     int localX, int localY, int localZ);

  /**
   * BlockEntity 条目结构（供枚举使用）
   */
  typedef struct
  {
    uint8_t localX;      // 0-15
    uint8_t localY;      // 0-15
    uint8_t localZ;      // 0-15
    uint8_t flags;       // 标志位
    int32_t nbtSize;     // NBT 数据大小
    const void *nbtData; // NBT 数据指针
  } CrustBlockEntityInfo;

  /**
   * 枚举 Section 内所有 BlockEntity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param outEntries 输出数组
   * @param maxCount 数组最大容量
   * @return 实际数量
   */
  CRUST_API int crust_enumerateBlockEntities(void *columnPtr, int sectionY,
                                             CrustBlockEntityInfo *outEntries,
                                             int maxCount);

  /**
   * 放弃暂存区
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API void crust_discardBlockEntityScratchpad(void *columnPtr, int sectionY);

  // ============================================================================
  // Tick 数据存储 (block_ticks, fluid_ticks)
  // ============================================================================

  /**
   * Tick 类型
   */
  typedef enum
  {
    CRUST_TICK_BLOCK = 0, // 方块 Tick
    CRUST_TICK_FLUID = 1  // 流体 Tick
  } CrustTickType;

  /**
   * Tick 优先级 (对应原版 TickPriority)
   */
  typedef enum
  {
    CRUST_TICK_PRIORITY_EXTREMELY_HIGH = -3,
    CRUST_TICK_PRIORITY_VERY_HIGH = -2,
    CRUST_TICK_PRIORITY_HIGH = -1,
    CRUST_TICK_PRIORITY_NORMAL = 0,
    CRUST_TICK_PRIORITY_LOW = 1,
    CRUST_TICK_PRIORITY_VERY_LOW = 2,
    CRUST_TICK_PRIORITY_EXTREMELY_LOW = 3
  } CrustTickPriority;

  /**
   * Tick 条目信息 (供枚举使用)
   * 与原版 ScheduledTick 完全兼容 (triggerTick 为 int64)
   */
  typedef struct
  {
    int16_t localX; // Section 内 X (0-15)，Chunk 枚举时为世界 X & 15
    int16_t localY; // Section 内 Y (0-15)，Chunk 枚举时为世界 Y
    int16_t localZ; // Section 内 Z (0-15)，Chunk 枚举时为世界 Z & 15
    int16_t reserved;
    uint16_t targetId;    // Block/Fluid ID
    int8_t priority;      // TickPriority
    uint8_t tickType;     // 0=block, 1=fluid
    int32_t padding;      // 对齐填充
    int64_t triggerTick;  // 触发时间 (绝对 gameTime)，与 Java long 兼容
    int64_t subTickOrder; // 同 tick 内的排序序号
  } CrustTickInfo;

  /**
   * 获取或创建 Section 的 Tick 数据容器
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return tick_data_id，失败返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_getOrCreateTickData(void *columnPtr, int sectionY);

  /**
   * 获取 Section 的 Tick 数量
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param tickType 类型 (CRUST_TICK_BLOCK 或 CRUST_TICK_FLUID)，-1 表示所有
   */
  CRUST_API int crust_getTickCount(void *columnPtr, int sectionY, int tickType);

  /**
   * 添加 Tick
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param localX, localY, localZ Section 内坐标 (0-15)
   * @param targetId Block/Fluid ID
   * @param delay 延迟 tick 数
   * @param gameTime 当前游戏时间
   * @param subTickOrder 同 tick 内的排序序号
   * @param priority 优先级
   * @param tickType 类型 (0=block, 1=fluid)
   * @return 1=成功, 0=已存在相同 tick
   */
  CRUST_API int crust_addTick(void *columnPtr, int sectionY,
                              int localX, int localY, int localZ,
                              uint16_t targetId, int32_t delay, int64_t gameTime,
                              int64_t subTickOrder, int8_t priority, int tickType);

  /**
   * 移除 Tick (按位置和类型)
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_removeTick(void *columnPtr, int sectionY,
                                 int localX, int localY, int localZ, int tickType);

  /**
   * 移除 Tick (精确匹配位置+类型+ID)
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_removeTickExact(void *columnPtr, int sectionY,
                                      int localX, int localY, int localZ,
                                      uint16_t targetId, int tickType);

  /**
   * 检查是否存在 Scheduled Tick
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_hasScheduledTick(void *columnPtr, int sectionY,
                                       int localX, int localY, int localZ,
                                       uint16_t targetId, int tickType);

  /**
   * 枚举 Section 内所有 Tick
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param tickType 类型，-1 表示所有
   */
  CRUST_API int crust_enumerateTicks(void *columnPtr, int sectionY,
                                     int tickType, CrustTickInfo *outEntries, int maxCount);

  /**
   * 获取到期的 Tick
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param gameTime 当前游戏时间
   */
  CRUST_API int crust_getExpiredTicks(void *columnPtr, int sectionY,
                                      int64_t gameTime, int tickType,
                                      CrustTickInfo *outEntries, int maxCount);

  /**
   * 移除到期的 Tick
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 移除的数量
   */
  CRUST_API int crust_removeExpiredTicks(void *columnPtr, int sectionY,
                                         int64_t gameTime, int tickType);

  /**
   * 清空 Section 的所有 Tick
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param tickType 类型，-1 表示所有
   */
  CRUST_API void crust_clearTicks(void *columnPtr, int sectionY, int tickType);

  // ============================================================================
  // Chunk 级别 Tick 聚合 API (Column-based)
  // ============================================================================

  /**
   * 获取 Chunk 的 Tick 总数 (聚合该 Chunk 下所有 Section)
   * @param columnPtr ChunkColumn* 指针
   */
  CRUST_API int crust_getChunkTickCount(void *columnPtr, int tickType);

  /**
   * 枚举 Chunk 内所有 Tick (聚合所有 Section)
   * @param columnPtr ChunkColumn* 指针
   * @note 输出的 localY 是世界 Y 坐标，不是 Section 内坐标
   */
  CRUST_API int crust_enumerateChunkTicks(void *columnPtr,
                                          int tickType, CrustTickInfo *outEntries, int maxCount);

  // ============================================================================
  // Entity 数据存储
  // ============================================================================

  /**
   * Entity 条目信息 (供枚举使用)
   *
   * 与 EntityIndex (64B) 对应，包含常用物理属性
   * 位置/速度/生命值等高频属性可直接访问，无需解析 NBT
   */
  typedef struct
  {
    // 基本标识
    uint64_t uuidHigh;  // UUID 高 64 位
    uint64_t uuidLow;   // UUID 低 64 位
    uint8_t typeId;     // EntityType 注册 ID
    uint8_t flags;      // 标志位 (EntityFlags)
    uint8_t flags2;     // 扩展标志位 (EntityFlags2)
    uint8_t bbWidth;    // 碰撞箱宽度 (×0.05m)
    uint8_t bbHeight;   // 碰撞箱高度 (×0.05m)
    uint8_t onGround;   // 是否在地面
    uint8_t fallFlying; // 鞘翅飞行
    uint8_t reserved1;
    uint32_t containerPageId; // 容器页 ID (0xFFFFFFFF = 无容器)

    // 位置 (相对于 Section 原点)
    float posX;
    float posY;
    float posZ;

    // 速度
    float motionX;
    float motionY;
    float motionZ;

    // 状态
    float health; // 生命值 (LivingEntity)
    int16_t fire; // 燃烧时间
    int16_t reserved2;

    // NBT 数据
    int32_t nbtSize;     // NBT 数据大小
    const void *nbtData; // NBT 数据指针
  } CrustEntityInfo;

  /**
   * 获取或创建 Section 的 Entity 数据容器
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return entity_data_id，失败返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_getOrCreateEntityData(void *columnPtr, int sectionY);

  /**
   * 获取 Section 的 Entity 数量
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_getEntityCount(void *columnPtr, int sectionY);

  /**
   * 添加 Entity
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param uuidHigh UUID 高 64 位
   * @param uuidLow UUID 低 64 位
   * @param typeId EntityType 注册 ID
   * @param nbtData NBT 二进制数据
   * @param nbtSize NBT 数据大小
   * @return 1=成功, 0=已存在
   */
  CRUST_API int crust_addEntity(void *columnPtr, int sectionY,
                                uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                                const void *nbtData, int nbtSize);

  /**
   * 更新 Entity NBT
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_updateEntity(void *columnPtr, int sectionY,
                                   uint64_t uuidHigh, uint64_t uuidLow,
                                   const void *nbtData, int nbtSize);

  /**
   * 移除 Entity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_removeEntity(void *columnPtr, int sectionY,
                                   uint64_t uuidHigh, uint64_t uuidLow);

  /**
   * 移动 Entity 到另一个 Section
   * 用于实体跨 section 边界移动
   *
   * @param fromColumnPtr 源 ChunkColumn* 指针
   * @param fromSectionY 源 Section Y 坐标
   * @param toColumnPtr 目标 ChunkColumn* 指针
   * @param toSectionY 目标 Section Y 坐标
   * @param uuidHigh, uuidLow 实体 UUID
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_moveEntity(void *fromColumnPtr, int fromSectionY,
                                 void *toColumnPtr, int toSectionY,
                                 uint64_t uuidHigh, uint64_t uuidLow);

  /**
   * 检查 Entity 是否存在
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_hasEntity(void *columnPtr, int sectionY,
                                uint64_t uuidHigh, uint64_t uuidLow);

  /**
   * 获取 Entity NBT 数据
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return NBT 数据指针，不存在返回 NULL
   */
  CRUST_API const void *crust_getEntityNbt(void *columnPtr, int sectionY,
                                           uint64_t uuidHigh, uint64_t uuidLow, int *outSize);

  /**
   * 设置 Entity 的容器页 ID
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_setEntityContainer(void *columnPtr, int sectionY,
                                         uint64_t uuidHigh, uint64_t uuidLow,
                                         uint32_t containerPageId);

  /**
   * 获取 Entity 的容器页 ID
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 容器页 ID，无容器返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_getEntityContainer(void *columnPtr, int sectionY,
                                              uint64_t uuidHigh, uint64_t uuidLow);

  // ============================================================================
  // Handle-based Entity API (O(1) 操作, Column-based)
  // ============================================================================

  /**
   * 添加 Entity 并返回 handle (扩展版本)
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 成功返回 handle，失败返回 INVALID_ENTITY_HANDLE (0xFFFFFFFF)
   */
  CRUST_API uint32_t crust_addEntityEx(void *columnPtr, int sectionY,
                                       uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                                       const void *nbtData, int nbtSize);

  /**
   * 通过 UUID 查找 Entity handle
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 成功返回 handle，失败返回 INVALID_ENTITY_HANDLE (0xFFFFFFFF)
   */
  CRUST_API uint32_t crust_findEntityHandle(void *columnPtr, int sectionY,
                                            uint64_t uuidHigh, uint64_t uuidLow);

  /**
   * 通过 handle 更新 Entity NBT (O(1))
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_updateEntityByHandle(void *columnPtr, int sectionY,
                                           uint32_t handle,
                                           const void *nbtData, int nbtSize);

  /**
   * 通过 handle 移除 Entity (O(1))
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_removeEntityByHandle(void *columnPtr, int sectionY,
                                           uint32_t handle);

  /**
   * 通过 handle 移动 Entity 到另一个 Section (O(1))
   * @param fromColumnPtr 源 ChunkColumn* 指针
   * @param fromSectionY 源 Section Y 坐标
   * @param toColumnPtr 目标 ChunkColumn* 指针
   * @param toSectionY 目标 Section Y 坐标
   */
  CRUST_API int crust_moveEntityByHandle(void *fromColumnPtr, int fromSectionY,
                                         void *toColumnPtr, int toSectionY,
                                         uint32_t handle);

  /**
   * 通过 handle 获取 Entity NBT (O(1))
   * @param columnPtr ChunkColumn* 指针，用于获取 World 上下文
   * @param handle Entity 句柄
   * @param outSize 输出 NBT 大小
   */
  CRUST_API const void *crust_getEntityNbtByHandle(void *columnPtr, uint32_t handle, int *outSize);

  /**
   * 通过 handle 设置 Entity 容器页 ID (O(1))
   * @param columnPtr ChunkColumn* 指针，用于获取 World 上下文
   */
  CRUST_API int crust_setEntityContainerByHandle(void *columnPtr, uint32_t handle, uint32_t containerPageId);

  /**
   * 通过 handle 获取 Entity 容器页 ID (O(1))
   * @param columnPtr ChunkColumn* 指针，用于获取 World 上下文
   */
  CRUST_API uint32_t crust_getEntityContainerByHandle(void *columnPtr, uint32_t handle);

  /**
   * 通过 handle 获取 Entity 完整信息 (O(1))
   * @param columnPtr ChunkColumn* 指针，用于获取 World 上下文
   */
  CRUST_API int crust_getEntityInfoByHandle(void *columnPtr, uint32_t handle, CrustEntityInfo *outInfo);

  /**
   * 枚举 Section 内所有 Entity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_enumerateEntities(void *columnPtr, int sectionY,
                                        CrustEntityInfo *outEntries, int maxCount);

  /**
   * 按类型枚举 Entity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_enumerateEntitiesByType(void *columnPtr, int sectionY,
                                              uint8_t typeId,
                                              CrustEntityInfo *outEntries, int maxCount);

  /**
   * 分配 Entity 暂存区供 Java 直接写入
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API void *crust_allocEntityScratchpad(void *columnPtr, int sectionY, int size);

  /**
   * 提交暂存区数据为 Entity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_commitEntity(void *columnPtr, int sectionY,
                                   uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId, int actualSize);

  /**
   * 放弃 Entity 暂存区
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API void crust_discardEntityScratchpad(void *columnPtr, int sectionY);

  /**
   * 清空 Section 的所有 Entity
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API void crust_clearEntities(void *columnPtr, int sectionY);

  // ============================================================================
  // Entity 物理属性 API (内联属性，无需解析 NBT，Column-based)
  // ============================================================================

  /**
   * 获取 Entity 的完整信息 (按 UUID)
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 成功返回 1，不存在返回 0
   */
  CRUST_API int crust_getEntityInfo(void *columnPtr, int sectionY,
                                    uint64_t uuidHigh, uint64_t uuidLow,
                                    CrustEntityInfo *outInfo);

  /**
   * 设置 Entity 的位置 (相对于 Section 原点)
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_setEntityPosition(void *columnPtr, int sectionY,
                                        uint64_t uuidHigh, uint64_t uuidLow,
                                        float posX, float posY, float posZ);

  /**
   * 设置 Entity 的速度
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_setEntityMotion(void *columnPtr, int sectionY,
                                      uint64_t uuidHigh, uint64_t uuidLow,
                                      float motionX, float motionY, float motionZ);

  /**
   * 设置 Entity 的生命值
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_setEntityHealth(void *columnPtr, int sectionY,
                                      uint64_t uuidHigh, uint64_t uuidLow,
                                      float health);

  /**
   * 设置 Entity 的状态标志
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param onGround 是否在地面
   * @param fallFlying 鞘翅飞行状态
   * @param fire 燃烧时间 (tick)
   */
  CRUST_API int crust_setEntityState(void *columnPtr, int sectionY,
                                     uint64_t uuidHigh, uint64_t uuidLow,
                                     uint8_t onGround, uint8_t fallFlying, int16_t fire);

  /**
   * 设置 Entity 的碰撞箱尺寸
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param bbWidth 碰撞箱宽度 (×0.05m)
   * @param bbHeight 碰撞箱高度 (×0.05m)
   */
  CRUST_API int crust_setEntityBoundingBox(void *columnPtr, int sectionY,
                                           uint64_t uuidHigh, uint64_t uuidLow,
                                           uint8_t bbWidth, uint8_t bbHeight);

  /**
   * 设置 Entity 的标志位
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param flags 基本标志位 (EntityFlags)
   * @param flags2 扩展标志位 (EntityFlags2)
   */
  CRUST_API int crust_setEntityFlags(void *columnPtr, int sectionY,
                                     uint64_t uuidHigh, uint64_t uuidLow,
                                     uint8_t flags, uint8_t flags2);

  // ============================================================================
  // Chunk 级别 Entity 聚合 API (Column-based)
  // ============================================================================

  /**
   * 获取 Chunk 的 Entity 总数 (聚合该 Chunk 下所有 Section)
   * @param columnPtr ChunkColumn* 指针
   */
  CRUST_API int crust_getChunkEntityCount(void *columnPtr);

  /**
   * 枚举 Chunk 内所有 Entity (聚合所有 Section)
   * @param columnPtr ChunkColumn* 指针
   */
  CRUST_API int crust_enumerateChunkEntities(void *columnPtr,
                                             CrustEntityInfo *outEntries, int maxCount);

  // ============================================================================
  // Structure 数据存储 API (Section 级别, Column-based)
  // ============================================================================

  /**
   * 设置 Section 的 StructureStart
   *
   * 对应原版 NBT: structures/starts/<structure_id>
   * 格式: {id, ChunkX, ChunkZ, references, Children[]}
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param structureTypeId 结构类型 ID (由注册表分配)
   * @param startChunkX 结构起始区块 X
   * @param startChunkZ 结构起始区块 Z
   * @param references 引用计数
   * @param childrenNbt Children 数组的 NBT 数据 (已序列化)
   * @param childrenNbtSize NBT 数据大小
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_setStructureStart(void *columnPtr, int sectionY,
                                        uint16_t structureTypeId,
                                        int32_t startChunkX, int32_t startChunkZ,
                                        int32_t references,
                                        const void *childrenNbt, int childrenNbtSize);

  /**
   * 获取 Section 的 StructureStart
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param structureTypeId 结构类型 ID
   * @param outStartChunkX 输出起始区块 X
   * @param outStartChunkZ 输出起始区块 Z
   * @param outReferences 输出引用计数
   * @param outChildrenNbt 输出 Children NBT 指针
   * @param outChildrenNbtSize 输出 NBT 大小
   * @return 1=找到, 0=未找到
   */
  CRUST_API int crust_getStructureStart(void *columnPtr, int sectionY,
                                        uint16_t structureTypeId,
                                        int32_t *outStartChunkX, int32_t *outStartChunkZ,
                                        int32_t *outReferences,
                                        const void **outChildrenNbt, int *outChildrenNbtSize);

  /**
   * 移除 Section 的 StructureStart
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param structureTypeId 结构类型 ID
   * @return 1=已移除, 0=未找到
   */
  CRUST_API int crust_removeStructureStart(void *columnPtr, int sectionY,
                                           uint16_t structureTypeId);

  /**
   * 获取 Section 的 StructureStart 数量
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_getStructureStartCount(void *columnPtr, int sectionY);

  /**
   * 添加 Structure 引用
   *
   * 对应原版 NBT: structures/References/<structure_id> (LongArray)
   * 每个 int64 是 ChunkPos.toLong() 格式
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param structureTypeId 结构类型 ID
   * @param chunkPos ChunkPos.toLong() 格式的区块位置
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_addStructureReference(void *columnPtr, int sectionY,
                                            uint16_t structureTypeId, int64_t chunkPos);

  /**
   * 批量设置 Structure 引用 (覆盖现有)
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param structureTypeId 结构类型 ID
   * @param chunkPositions ChunkPos.toLong() 格式的区块位置数组
   * @param count 数组长度
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_setStructureReferences(void *columnPtr, int sectionY,
                                             uint16_t structureTypeId,
                                             const int64_t *chunkPositions, int count);

  /**
   * 获取 Structure 引用
   *
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param structureTypeId 结构类型 ID
   * @param outPositions 输出缓冲区
   * @param maxCount 缓冲区最大容量
   * @param outActualCount 输出实际数量
   * @return 1=找到, 0=未找到
   */
  CRUST_API int crust_getStructureReferences(void *columnPtr, int sectionY,
                                             uint16_t structureTypeId,
                                             int64_t *outPositions, int maxCount,
                                             int *outActualCount);

  /**
   * 移除指定结构类型的所有引用
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_removeStructureReferences(void *columnPtr, int sectionY,
                                                uint16_t structureTypeId);

  /**
   * 清空 Section 的所有 Structure 数据
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API void crust_clearStructureData(void *columnPtr, int sectionY);

  /**
   * 检查 Section 是否有 Structure 数据
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_hasStructureData(void *columnPtr, int sectionY);

  // ============================================================================
  // Region IO API - 区域转储
  // ============================================================================

  /**
   * 转储区域到 .crust 文件
   *
   * 高效地将指定区块范围导出到文件，包含：
   * - 所有 Section 的方块数据
   * - 所有 Section 的光照数据
   * - 所有 Section 的 LODHeader
   *
   * @param worldId 世界 ID
   * @param minCx, minCz 最小区块坐标
   * @param maxCx, maxCz 最大区块坐标
   * @param path 输出文件路径 (UTF-8)
   * @return 导出的区块数量，负数表示错误
   *         -1 = 世界不存在
   *         -2 = 文件创建失败
   *         -3 = 写入失败
   */
  CRUST_API int crust_dumpRegion(int worldId,
                                 int minCx, int minCz,
                                 int maxCx, int maxCz,
                                 const char *path);

  /**
   * 从 .crust 文件加载区域
   *
   * @param worldId 目标世界 ID
   * @param path 输入文件路径 (UTF-8)
   * @param offsetX, offsetZ 偏移量（加载到不同位置）
   * @return 加载的区块数量，负数表示错误
   */
  CRUST_API int crust_loadRegion(int worldId,
                                 const char *path,
                                 int offsetX, int offsetZ);

  /**
   * 导出方块注册表到文件
   *
   * 用于离线测试，保存每个方块状态的属性（发光、不透明度等）
   *
   * @param path 输出文件路径 (UTF-8), 建议使用 .crustregistry 扩展名
   * @return 0=成功, -1=文件创建失败, -2=写入失败
   */
  CRUST_API int crust_dumpBlockRegistry(const char *path);

  // ============================================================================
  // RegionManager - V4 区域管理器 (LMDB 后端，支持单 chunk 随机读写)
  // ============================================================================

  /**
   * 获取区域大小常量 (每个区域文件包含 REGION_SIZE × REGION_SIZE 个 chunks)
   * @return 区域大小 (默认 32)
   */
  CRUST_API int32_t crust_getRegionSize();

  /**
   * 从 chunk 坐标计算 region 坐标
   * @param chunkX, chunkZ Chunk 坐标
   * @param outRegionX, outRegionZ 输出: Region 坐标
   */
  CRUST_API void crust_chunkToRegion(int32_t chunkX, int32_t chunkZ,
                                     int32_t *outRegionX, int32_t *outRegionZ);

  /**
   * 创建 RegionManager (V4 格式，LMDB 后端)
   *
   * @param basePath 区域文件存储目录 (UTF-8)
   * @param minSectionY 最小 Section Y (如 -4)
   * @param maxSectionY 最大 Section Y (如 19)
   * @return Manager ID，失败返回 -1
   */
  CRUST_API int crust_createRegionManager(const char *basePath,
                                          int8_t minSectionY,
                                          int8_t maxSectionY);

  /**
   * 销毁 RegionManager
   */
  CRUST_API void crust_destroyRegionManager(int managerId);

  /**
   * 绑定 World 到 RegionManager
   *
   * 绑定后，World 在 inflate Section 时会自动从 LMDB 加载数据。
   * 这是实现按需加载的关键 API。
   *
   * @param worldId World ID
   * @param managerId RegionManager ID
   * @return 成功返回 true
   */
  CRUST_API bool crust_bindWorldToRegionManager(int worldId, int managerId);

  /**
   * 检查区域数据库是否存在
   */
  CRUST_API bool crust_regionFileExists(int managerId,
                                        int32_t chunkX, int32_t chunkZ);

  /**
   * 检查 chunk 是否存在于文件中
   */
  CRUST_API bool crust_chunkExistsInFile(int managerId,
                                         int32_t chunkX, int32_t chunkZ);

  /**
   * 保存单个 chunk (V4 核心功能 - 真正的单 chunk 随机写入)
   *
   * @param managerId RegionManager ID
   * @param worldId World ID
   * @param chunkX Chunk X 坐标
   * @param chunkZ Chunk Z 坐标
   * @return 成功返回 true
   */
  CRUST_API bool crust_saveChunk(int managerId, int worldId,
                                 int32_t chunkX, int32_t chunkZ);

  /**
   * 删除单个 chunk (V4 新功能)
   *
   * @param managerId RegionManager ID
   * @param chunkX Chunk X 坐标
   * @param chunkZ Chunk Z 坐标
   * @return 成功返回 true
   */
  CRUST_API bool crust_deleteChunk(int managerId,
                                   int32_t chunkX, int32_t chunkZ);

  /**
   * 保存单个区域
   * @return 保存的 chunk 数量，失败返回 -1
   */
  CRUST_API int crust_saveRegion(int managerId, int worldId,
                                 int32_t regionX, int32_t regionZ);

  /**
   * 保存所有脏 Section（基于 GlobalDirtyTracker）
   *
   * 从 GlobalDirtyTracker 获取所有标记为 UNSAVED 的 Section，
   * 按 Chunk 聚合后保存。这是推荐的保存方式。
   *
   * @param managerId RegionManager ID
   * @param worldId 世界 ID
   * @return 保存的 Section 数量，失败返回 -1
   */
  CRUST_API int crust_saveDirtySections(int managerId, int worldId);

  /**
   * 检查是否有脏 Section 需要保存
   * @param worldId 世界 ID (未使用，保留用于未来多世界支持)
   * @return 1 = 有脏数据，0 = 无
   */
  CRUST_API int crust_hasDirtySections(int worldId);

  /**
   * 保存 World 中所有 chunks (已废弃，使用 crust_saveDirtySections)
   * @return 保存的 chunk 数量，失败返回 -1
   */
  CRUST_API int crust_saveAllChunks(int managerId, int worldId);

  /**
   * 保存指定范围内的 chunks
   * @return 保存的 chunk 数量，失败返回 -1
   */
  CRUST_API int crust_saveChunksInRange(int managerId, int worldId,
                                        int32_t minCx, int32_t minCz,
                                        int32_t maxCx, int32_t maxCz);

  /**
   * 加载单个 chunk
   * @return 成功返回 true
   */
  CRUST_API bool crust_loadChunk(int managerId, int worldId,
                                 int32_t chunkX, int32_t chunkZ);

  /**
   * 加载单个区域 (注意: 这个与 crust_loadRegion 老 API 不同)
   * @return 加载的 chunk 数量，失败返回 -1
   */
  CRUST_API int crust_loadRegionEx(int managerId, int worldId,
                                   int32_t regionX, int32_t regionZ);

  /**
   * 加载指定范围内的 chunks
   * @return 加载的 chunk 数量，失败返回 -1
   */
  CRUST_API int crust_loadChunksInRange(int managerId, int worldId,
                                        int32_t minCx, int32_t minCz,
                                        int32_t maxCx, int32_t maxCz);

  /**
   * 刷新所有缓存的数据库到磁盘 (V4)
   */
  CRUST_API void crust_flushRegionManager(int managerId);

  /**
   * 关闭指定区域的数据库缓存 (V4)
   */
  CRUST_API void crust_closeRegion(int managerId, int32_t regionX, int32_t regionZ);

  // ============================================================================
  // Crust IO 模块 - C API
  // 提供给 Java 通过 JNI/jextract 调用的网络编解码接口
  // ============================================================================

  // ----------------------------------------------------------------------------
  // ChunkColumn 直接编解码 (Per-World 架构)
  //
  // 注意：以下 API 取代了旧的 handle-based API (crust_encodeSectionDirect 等)。
  // 旧的 API 未正确实现 Per-World 池隔离，已被移除。
  // 新 API 使用 Column 指针，Column 内部持有 World* 引用可直接访问对应池。
  // ----------------------------------------------------------------------------

  /**
   * 通过 Column 指针编码 Section 到网络格式
   *
   * @param columnPtr ChunkColumn 指针（通过 crust_getChunkColumnAddress 获取）
   * @param sectionY Section Y 坐标 [-128, 127]
   * @param outputBuffer 输出缓冲区
   * @param bufferSize 缓冲区大小（建议 16KB）
   * @return 写入的字节数，失败返回-1
   */
  CRUST_API int32_t crust_encodeColumnSection(
      void *columnPtr,
      int sectionY,
      uint8_t *outputBuffer,
      int32_t bufferSize);

  /**
   * 通过 Column 指针从网络格式解码到 Section
   *
   * @param columnPtr ChunkColumn 指针
   * @param sectionY Section Y 坐标
   * @param inputBuffer 输入缓冲区
   * @param bufferSize 缓冲区大小
   * @return 读取的字节数，失败返回-1
   */
  CRUST_API int32_t crust_decodeColumnSection(
      void *columnPtr,
      int sectionY,
      const uint8_t *inputBuffer,
      int32_t bufferSize);

  /**
   * 通过 Column 指针计算 Section 编码后的大小
   *
   * @param columnPtr ChunkColumn 指针
   * @param sectionY Section Y 坐标
   * @return 编码后的字节数，失败返回-1
   */
  CRUST_API int32_t crust_calculateColumnSectionEncodedSize(
      void *columnPtr,
      int sectionY);

  // ----------------------------------------------------------------------------
  // Biome-only 编解码 (用于 ClientboundChunksBiomesPacket)
  // ----------------------------------------------------------------------------

  CRUST_API int32_t crust_encodeColumnSectionBiomesOnly(
      void *columnPtr,
      int sectionY,
      uint8_t *outputBuffer,
      int32_t bufferSize);

  CRUST_API int32_t crust_calculateColumnSectionBiomesEncodedSize(
      void *columnPtr,
      int sectionY);

  // ----------------------------------------------------------------------------
  // 光照数据直接访问
  // ----------------------------------------------------------------------------

  /**
   * 获取 Section 的 block light 数据指针
   * 数据已经是 2048 字节 nibble array 格式
   *
   * @param sectionHandle Section 句柄
   * @return 指向 2048 字节光照数据的指针，失败返回 NULL
   */
  CRUST_API const uint8_t *crust_getBlockLightDataDirect(uint32_t sectionHandle);

  /**
   * 获取 Section 的 sky light 数据指针
   *
   * @param sectionHandle Section 句柄
   * @return 指向 2048 字节光照数据的指针，失败返回 NULL
   */
  CRUST_API const uint8_t *crust_getSkyLightDataDirect(uint32_t sectionHandle);

  /**
   * 写入 block light 数据
   *
   * @param sectionHandle Section 句柄
   * @param lightData 2048 字节光照数据
   */
  CRUST_API void crust_setBlockLightDataDirect(uint32_t sectionHandle, const uint8_t *lightData);

  /**
   * 写入 sky light 数据
   *
   * @param sectionHandle Section 句柄
   * @param lightData 2048 字节光照数据
   */
  CRUST_API void crust_setSkyLightDataDirect(uint32_t sectionHandle, const uint8_t *lightData);

  // ============================================================================
  // Codec Profile 配置
  // ============================================================================

  /**
   * 设置编解码配置
   * 
   * 不同 MC 版本的 PalettedContainer 网络格式有差异，
   * Java 端在启动时探测格式并调用此函数配置 C++ 编解码器。
   * 
   * @param writeDataArrayLength 是否写 bit storage 长度前缀
   *        1 = 1.21.1 格式 (VarInt 长度 + long[])
   *        0 = 1.21.11+ 格式 (固定大小 long[], 无长度前缀)
   */
  CRUST_API void crust_setCodecProfile(int writeDataArrayLength);

  // ----------------------------------------------------------------------------
  // Light 编解码
  // ----------------------------------------------------------------------------

  /**
   * 编码单个区段的光照数据 (4096 -> 2048字节 nibble array)
   *
   * @param output 输出缓冲区 (至少2048字节)
   * @param lightValues 4096个光照值 (0-15)
   */
  CRUST_API void crust_encodeSectionLight(
      uint8_t *output,
      const uint8_t *lightValues);

  /**
   * 解码单个区段的光照数据 (2048字节 -> 4096)
   *
   * @param lightValues 输出: 4096个光照值
   * @param input 输入缓冲区 (2048字节)
   */
  CRUST_API void crust_decodeSectionLight(
      uint8_t *lightValues,
      const uint8_t *input);

  /**
   * 获取指定位置的光照值
   *
   * @param data 2048字节光照数据
   * @param x 0-15
   * @param y 0-15
   * @param z 0-15
   * @return 光照值 0-15
   */
  CRUST_API uint8_t crust_getLight(const uint8_t *data, int32_t x, int32_t y, int32_t z);

  /**
   * 设置指定位置的光照值
   *
   * @param data 2048字节光照数据
   * @param x 0-15
   * @param y 0-15
   * @param z 0-15
   * @param value 光照值 0-15
   */
  CRUST_API void crust_setLight(uint8_t *data, int32_t x, int32_t y, int32_t z, uint8_t value);

  // ----------------------------------------------------------------------------
  // VarInt 工具函数
  // ----------------------------------------------------------------------------

  /**
   * 计算 VarInt 编码后的字节数
   */
  CRUST_API int32_t crust_getVarIntSize(int32_t value);

  /**
   * 写入 VarInt
   *
   * @param buffer 输出缓冲区
   * @param bufferSize 缓冲区大小
   * @param value 值
   * @return 写入的字节数，失败返回-1
   */
  CRUST_API int32_t crust_writeVarInt(uint8_t *buffer, int32_t bufferSize, int32_t value);

  /**
   * 读取 VarInt
   *
   * @param buffer 输入缓冲区
   * @param bufferSize 缓冲区大小
   * @param value 输出: 读取的值
   * @return 读取的字节数，失败返回-1
   */
  CRUST_API int32_t crust_readVarInt(const uint8_t *buffer, int32_t bufferSize, int32_t *value);

  // ============================================================================
  // Container Storage API - 容器存储 (槽位/物品)
  // ============================================================================

  /**
   * 分配容器页
   *
   * @param worldId 世界 ID
   * @param slotCount 需要的槽位数 (5/9/27/54)
   * @param ownerId 所属实体 ID (可选, 0xFFFFFFFF = 无)
   * @return 页 ID，失败返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_allocContainerPage(int worldId, uint8_t slotCount, uint32_t ownerId);

  /**
   * 释放容器页
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   */
  CRUST_API void crust_freeContainerPage(int worldId, uint32_t pageId);

  /**
   * 获取容器槽位数量
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   * @return 槽位数量
   */
  CRUST_API int crust_getContainerSlotCount(int worldId, uint32_t pageId);

  /**
   * 获取容器槽位数据指针 (零拷贝直接访问)
   *
   * 返回的指针指向 SlotData 数组，每个槽位 16 字节:
   * [0-1]  item_id   : uint16
   * [2]    count     : uint8
   * [3]    flags     : uint8
   * [4-7]  aux_value : uint32 (耐久/药水ID等)
   * [8-11] extra_ref : uint32 (BlobStore ID 或子容器页 ID)
   * [12-15] reserved : uint32
   *
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   * @param outSlotCount 输出: 槽位数量
   * @return 槽位数据指针，失败返回 NULL
   */
  CRUST_API void *crust_getContainerSlotsPtr(int worldId, uint32_t pageId, uint8_t *outSlotCount);

  /**
   * 设置单个槽位
   *
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   * @param slotIndex 槽位索引
   * @param itemId 物品 ID (0 = 清空)
   * @param count 数量
   * @param flags 标志位 (0x01=有额外数据, 0x02=嵌套容器, 0x04=有耐久)
   * @param auxValue 附加值 (耐久/药水ID)
   * @param extraRef BlobStore ID 或子容器页 ID
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_setContainerSlot(int worldId, uint32_t pageId, uint8_t slotIndex,
                                       uint16_t itemId, uint8_t count, uint8_t flags,
                                       uint32_t auxValue, uint32_t extraRef);

  /**
   * 获取单个槽位数据
   *
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   * @param slotIndex 槽位索引
   * @param outItemId 输出: 物品 ID
   * @param outCount 输出: 数量
   * @param outFlags 输出: 标志位
   * @param outAuxValue 输出: 附加值
   * @param outExtraRef 输出: 额外引用
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_getContainerSlot(int worldId, uint32_t pageId, uint8_t slotIndex,
                                       uint16_t *outItemId, uint8_t *outCount, uint8_t *outFlags,
                                       uint32_t *outAuxValue, uint32_t *outExtraRef);

  /**
   * 清空槽位
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   * @param slotIndex 槽位索引
   */
  CRUST_API void crust_clearContainerSlot(int worldId, uint32_t pageId, uint8_t slotIndex);

  /**
   * 清空整个容器
   * @param worldId 世界 ID
   * @param pageId 容器页 ID
   */
  CRUST_API void crust_clearContainer(int worldId, uint32_t pageId);

  // ============================================================================
  // BlobStore API - 二进制大对象存储 (附魔/组件等)
  // ============================================================================

  /**
   * 存储或获取 Blob (自动去重)
   *
   * 相同内容返回相同 ID，自动增加引用计数
   *
   * @param worldId 世界 ID
   * @param data 二进制数据
   * @param size 数据大小
   * @return Blob ID，失败返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_internBlob(int worldId, const void *data, uint32_t size);

  /**
   * 获取 Blob 数据
   *
   * @param worldId 世界 ID
   * @param blobId Blob ID
   * @param outSize 输出: 数据大小
   * @return 数据指针，不存在返回 NULL
   */
  CRUST_API const void *crust_getBlob(int worldId, uint32_t blobId, uint32_t *outSize);

  /**
   * 增加 Blob 引用计数
   * @param worldId 世界 ID
   * @param blobId Blob ID
   */
  CRUST_API void crust_addBlobRef(int worldId, uint32_t blobId);

  /**
   * 减少 Blob 引用计数
   * @param worldId 世界 ID
   * @param blobId Blob ID
   */
  CRUST_API void crust_releaseBlobRef(int worldId, uint32_t blobId);

  // ============================================================================
  // BlockEntity Container API - 方块实体容器 (Column-based)
  // ============================================================================

  /**
   * 设置方块实体的容器引用
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 1=成功, 0=失败(方块实体不存在)
   */
  CRUST_API int crust_setBlockEntityContainer(void *columnPtr, int sectionY,
                                              int localX, int localY, int localZ,
                                              uint32_t containerPageId);

  /**
   * 获取方块实体的容器引用
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 容器页 ID，无容器返回 0xFFFFFFFF
   */
  CRUST_API uint32_t crust_getBlockEntityContainer(void *columnPtr, int sectionY,
                                                   int localX, int localY, int localZ);

  // ============================================================================
  // Handle-based BlockEntity API (O(1) 操作, Column-based)
  // ============================================================================

  /**
   * 设置方块实体并返回 handle (扩展版本)
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 成功返回 handle，失败返回 INVALID_BLOCK_ENTITY_HANDLE (0xFFFFFFFF)
   */
  CRUST_API uint32_t crust_setBlockEntityEx(void *columnPtr, int sectionY,
                                            int localX, int localY, int localZ,
                                            const void *nbtData, int nbtSize);

  /**
   * 通过坐标查找方块实体 handle
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   * @return 成功返回 handle，失败返回 INVALID_BLOCK_ENTITY_HANDLE (0xFFFFFFFF)
   */
  CRUST_API uint32_t crust_findBlockEntityHandle(void *columnPtr, int sectionY,
                                                 int localX, int localY, int localZ);

  /**
   * 通过 handle 更新方块实体 NBT (O(1))
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_updateBlockEntityByHandle(void *columnPtr, int sectionY,
                                                uint32_t handle,
                                                const void *nbtData, int nbtSize);

  /**
   * 通过 handle 移除方块实体 (O(1))
   * @param columnPtr ChunkColumn* 指针
   * @param sectionY Section Y 坐标 [-128, 127]
   */
  CRUST_API int crust_removeBlockEntityByHandle(void *columnPtr, int sectionY,
                                                uint32_t handle);

  /**
   * 通过 handle 获取方块实体 NBT (O(1))
   * @param columnPtr 区块列指针，用于获取对应 World 的 BlockEntityRegistry
   */
  CRUST_API const void *crust_getBlockEntityNbtByHandle(void *columnPtr, uint32_t handle, int *outSize);

  /**
   * 通过 handle 设置方块实体容器页 ID (O(1))
   * @param columnPtr 区块列指针，用于获取对应 World 的 BlockEntityRegistry
   */
  CRUST_API int crust_setBlockEntityContainerByHandle(void *columnPtr, uint32_t handle, uint32_t containerPageId);

  /**
   * 通过 handle 获取方块实体容器页 ID (O(1))
   * @param columnPtr 区块列指针，用于获取对应 World 的 BlockEntityRegistry
   */
  CRUST_API uint32_t crust_getBlockEntityContainerByHandle(void *columnPtr, uint32_t handle);

  /**
   * 通过 handle 获取方块实体完整信息 (O(1))
   * @param columnPtr 区块列指针，用于获取对应 World 的 BlockEntityRegistry
   */
  CRUST_API int crust_getBlockEntityInfoByHandle(void *columnPtr, uint32_t handle, CrustBlockEntityInfo *outInfo);

  // ============================================================================
  // DensityIR API - 密度函数 IR 评估
  // ============================================================================

  /**
   * 加载 IR 二进制数据到指定槽位
   * @param slot 槽位索引 (0-15)
   * @param data IR 二进制数据
   * @param size 数据大小
   * @return 1 成功, 0 失败
   */
  CRUST_API int crust_ir_load(int slot, const uint8_t *data, uint32_t size);

  /**
   * 卸载指定槽位的 IR
   * @param slot 槽位索引
   */
  CRUST_API void crust_ir_unload(int slot);

  /**
   * 设置噪声置换表
   * @param noiseIndex 噪声索引
   * @param permutation 256 字节置换表
   * @return 1 成功, 0 失败
   */
  CRUST_API int crust_ir_set_noise_permutation(int noiseIndex, const uint8_t *permutation);

  /**
   * 设置噪声参数
   * @param noiseIndex 噪声索引
   * @param seedLo 种子低 64 位
   * @param seedHi 种子高 64 位
   * @param firstOctave 起始八度
   * @param octaveCount 八度数量
   * @param amplitudes 振幅数组
   * @return 1 成功, 0 失败
   */
  CRUST_API int crust_ir_set_noise_params(int noiseIndex, int64_t seedLo, int64_t seedHi,
                                          int firstOctave, int octaveCount, const double *amplitudes);

  /**
   * 单点评估
   * @param slot 槽位索引
   * @param x, y, z 坐标
   * @return 密度值
   */
  CRUST_API double crust_ir_evaluate(int slot, int x, int y, int z);

  /**
   * 整个 Section 评估 (16x16x16 = 4096 个点)
   * @param slot 槽位索引
   * @param sectionX, sectionY, sectionZ Section 坐标
   * @param output 输出数组 (至少 4096 个 double)
   */
  CRUST_API void crust_ir_evaluate_section(int slot, int sectionX, int sectionY, int sectionZ,
                                           double *output);

  /**
   * 获取 IR 节点数量
   */
  CRUST_API int crust_ir_get_node_count(int slot);

  /**
   * 获取 IR 噪声数量
   */
  CRUST_API int crust_ir_get_noise_count(int slot);

  /**
   * 获取 IR 样条数量
   */
  CRUST_API int crust_ir_get_spline_count(int slot);

  /**
   * 获取 IR 中 PerlinSimplexNoise 数量
   */
  CRUST_API int crust_ir_get_perlin_simplex_count(int slot);

  /**
   * 评估指定 PerlinSimplexNoise
   * @param slot 槽位索引
   * @param noiseIndex PerlinSimplexNoise 索引
   * @param x X 坐标
   * @param y Y 坐标 (2D simplex 中实际是第二个坐标)
   * @param useNoiseOffsets 是否使用噪声偏移
   * @return 噪声值
   */
  CRUST_API double crust_ir_evaluate_perlin_simplex(int slot, int noiseIndex, double x, double y, int useNoiseOffsets);

  // ============================================================================
  // 进程注册表 API (GUI 发现活跃进程)
  // ============================================================================

  /**
   * 打开进程注册表 (只读模式)
   * @param outHandle 输出句柄
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_openProcessRegistry(void **outHandle);

  /**
   * 关闭进程注册表
   * @param handle 注册表句柄
   */
  CRUST_API void crust_closeProcessRegistry(void *handle);

  /**
   * 获取活跃进程数量
   * @param handle 注册表句柄
   * @return 活跃进程数量
   */
  CRUST_API int crust_getActiveProcessCount(void *handle);

  /**
   * 获取活跃进程信息
   * @param handle 注册表句柄
   * @param index 进程索引
   * @param outPid 输出 PID
   * @param outIpcChannelName 输出 IPC 通道名 (需分配至少 128 字节)
   * @param outWorldCount 输出世界数量
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_getProcessInfo(void *handle, int index,
                                     uint32_t *outPid,
                                     char *outIpcChannelName,
                                     int *outWorldCount);

  /**
   * 获取进程的世界信息
   * @param handle 注册表句柄
   * @param processIndex 进程索引
   * @param worldIndex 世界索引
   * @param outWorldId 输出世界 ID
   * @param outWorldName 输出世界名称 (需分配至少 64 字节)
   * @param outSharedMemoryName 输出共享内存名称 (需分配至少 128 字节)
   * @return 1=成功, 0=失败
   */
  CRUST_API int crust_getProcessWorldInfo(void *handle, int processIndex, int worldIndex,
                                          int32_t *outWorldId,
                                          char *outWorldName,
                                          char *outSharedMemoryName);

  /**
   * 清理死进程条目
   * @param handle 注册表句柄
   * @param timeoutMs 心跳超时毫秒
   * @return 清理的进程数
   */
  CRUST_API int crust_cleanupDeadProcesses(void *handle, int timeoutMs);

  // ============================================================================
  // ServiceScheduler — 調度器 API
  // ============================================================================

  /** 啟動 ServiceScheduler，workerCount=0 表示自動偵測 CPU 核心數 */
  CRUST_API int crust_schedulerStart(int workerCount);

  /** 停止 ServiceScheduler 並銷毀所有服務 */
  CRUST_API void crust_schedulerStop();

  /** 調度器是否正在運行 */
  CRUST_API int crust_schedulerIsRunning();

  /** 取得 worker 線程數 */
  CRUST_API uint32_t crust_schedulerGetWorkerCount();

  /** 取得已註冊的服務數 */
  CRUST_API uint32_t crust_schedulerGetServiceCount();

  /** 取得特定 worker 的 CPU 使用率 [0.0, 1.0] */
  CRUST_API float crust_schedulerGetWorkerUtilization(uint32_t workerIndex);

  /** 提交一次性任務到共享工作池 */
  CRUST_API int crust_schedulerSubmitJob(void (*taskFn)(void *userData), void *userData);

  // ============================================================================
  // GPU Generation Service — GPU 世界生成 API
  // ============================================================================

  /**
   * 為指定世界創建 GPU 生成服務
   * @param worldId       世界 ID
   * @param ringCapacity  環形緩衝區容量（0 = 預設 512）
   * @param maxBatchSize  每次 tick 最大批次大小（0 = 預設 32）
   * @return 1=成功, 0=失敗
   */
  CRUST_API int crust_gpuGenServiceCreate(int worldId, uint32_t ringCapacity,
                                          uint32_t maxBatchSize);

  /** 取得 GPU 生成環形緩衝區的記憶體地址 (供 Java FFM 使用) */
  CRUST_API uint64_t crust_gpuGenRingAddress(int worldId);

  /** 取得 GPU 生成環形緩衝區的總大小 (bytes) */
  CRUST_API uint64_t crust_gpuGenRingSize(int worldId);

  /** 取得已處理的請求數量 */
  CRUST_API uint64_t crust_gpuGenGetProcessedCount(int worldId);

  /** 取得已生成的 section 數量 */
  CRUST_API uint64_t crust_gpuGenGetSectionsGenerated(int worldId);

  // ============================================================================
  // Beardifier 異步提交 Ring
  // ============================================================================

  /**
   * 為指定世界創建 Beardifier 異步提交 Ring
   *
   * 必須在 crust_gpuGenServiceCreate 之後調用。
   * Java 端準備好結構數據後寫入此 Ring，GPU 會異步重算受影響的 section。
   *
   * @param worldId    世界 ID
   * @param capacity   slot 數量 (0 = 預設 256)
   * @param slotSize   每個 slot 的數據區大小 bytes (0 = 預設 4096)
   * @return 1=成功, 0=失敗
   */
  CRUST_API int crust_beardifierRingCreate(int worldId, uint32_t capacity, uint32_t slotSize);

  /** 取得 Beardifier Ring 的共享記憶體地址 (供 Java FFM 使用) */
  CRUST_API uint64_t crust_beardifierRingAddress(int worldId);

  /** 取得 Beardifier Ring 的共享記憶體大小 (bytes) */
  CRUST_API uint64_t crust_beardifierRingSize(int worldId);

  // ============================================================================
  // CompletionRing API (Java 讀取 GPU 完成事件)
  // ============================================================================

  /** 取得 GPU 完成環形緩衝區的記憶體地址 (供 Java FFM 使用) */
  CRUST_API uint64_t crust_gpuCompletionRingAddress(int worldId);

  /** 取得 GPU 完成環形緩衝區的總大小 (bytes) */
  CRUST_API uint64_t crust_gpuCompletionRingSize(int worldId);

  // ============================================================================
  // GPU 延遲釋放 API
  // ============================================================================

  /**
   * 標記 ChunkColumn 進入 GPU 飛行狀態 (增加引用計數)
   * Java 必須在將請求寫入 Ring 前呼叫此函數。
   * GPU 完成後 Native 端自動釋放引用。
   *
   * @param columnAddr ChunkColumn* 裸指針地址
   */
  CRUST_API void crust_columnGpuAcquire(uint64_t columnAddr);

  // ============================================================================
  // GPU 系統初始化 API
  // ============================================================================

  /**
   * 初始化 GPU 系統 (VulkanCore → ResourceSystem → PipelineSystem → ComputeEngine)
   * @return 0=成功, 非 0=失敗
   */
  CRUST_API int32_t crust_gpu_initialize();

  /**
   * 關閉 GPU 系統
   */
  CRUST_API void crust_gpu_shutdown();

  /**
   * 檢查 GPU 是否可用
   * @return 1=可用, 0=不可用
   */
  CRUST_API int32_t crust_gpu_is_available();

#endif /* CRUST_API_C_H */
