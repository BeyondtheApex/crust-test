/**
 * Crust Memory Layout - FFM 直接内存访问支持
 *
 * 本文件定义所有 C++ 结构体的内存布局常量，供 Java FFM 直接读写。
 *
 * 设计原则：
 * 1. 所有偏移量都是编译时常量
 * 2. 使用 static_assert 验证布局正确性
 * 3. Java 端通过 MemorySegment + 偏移量直接访问
 * 4. 避免 JNI 调用开销
 *
 * 使用方式 (Java):
 *   MemorySegment column = ...; // ChunkColumn 内存地址
 *   long status = column.get(JAVA_LONG, CRUST_COLUMN_OFFSET_COMPLETED_MASK);
 */

#ifndef CRUST_MEMORY_LAYOUT_H
#define CRUST_MEMORY_LAYOUT_H

// ============================================================================
// ChunkColumn 内存布局常量
// ============================================================================
//
// ChunkColumn 对象总大小: 4608 bytes (64字节对齐)
//
// 注意: 第一个成员是 World* world_ 指针 (8 bytes)
// alignas(64) 的 heightmapData_ 使其从固定偏移量 1152 开始
//
// 内存布局图 (x64):
// ┌─────────────────────────────────────────────────────────────────┐
// │ Offset 0:    world_                  8 bytes (World* 指针)      │
// │ Offset 8:    existsMask_[4]         32 bytes (4 × uint64_t)     │
// │ Offset 40:   nonEmptyMask_[4]       32 bytes (4 × uint64_t)     │
// │ Offset 72:   sectionHandles_[256] 1024 bytes (256 × uint32_t)   │
// │              内联句柄数组，支持跨进程共享内存访问                 │
// │ Offset 1096: chunkX_                 4 bytes (int32_t)          │
// │ Offset 1100: chunkZ_                 4 bytes (int32_t)          │
// │ Offset 1104: sectionCount_           2 bytes (int16_t)          │
// │ Offset 1106: cachedTopY_             2 bytes (int16_t)          │
// │ Offset 1108: cachedBottomY_          2 bytes (int16_t)          │
// │ Offset 1110: flags_                  2 bytes (uint16_t)         │
// │ Offset 1112: [padding]              40 bytes (对齐到 1152)      │
// ├─────────────────────────────────────────────────────────────────┤
// │ Offset 1152: heightmapData_[1024] 2048 bytes (alignas(64))      │
// │              - WORLD_SURFACE:       offset 1152, 256 int16_t    │
// │              - MOTION_BLOCKING:     offset 1664, 256 int16_t    │
// │              - OCEAN_FLOOR:         offset 2176, 256 int16_t    │
// │              - MOTION_BLOCKING_NL:  offset 2688, 256 int16_t    │
// ├─────────────────────────────────────────────────────────────────┤
// │ Offset 3200: surfaceSectionY_[16][16]  256 bytes (int8_t)       │
// │ Offset 3456: needsGenerationMask_[4]    32 bytes (uint64_t)     │
// │ Offset 3488: completedMask_[4]          32 bytes (uint64_t)     │
// │ Offset 3520: veResult_                   8 bytes (LightweightVE)│
// │              包含 surfaceY, surfaceSectionY, flags, cache2dSlot │
// │ Offset 3536: cache2dGrid_             704 bytes (Cache2DGrid)   │
// │              11 种 2D 噪声 × 16 采样点 (7 标准 + 4 Large Biomes) │
// │ Offset 4240: gpuCacheSlot_              4 bytes (int32_t)       │
// │ Offset 4244: [padding]                 44 bytes (对齐到 4288)   │
// ├─────────────────────────────────────────────────────────────────┤
// │ Offset 4288: sectionStatus_[256]       256 bytes (調度器緩存)   │
// │              每字節 = GenerationStatus，索引 = sectionY + 128   │
// │              Java 調度器通過 FFM 直接讀取，連續內存高效掃描     │
// ├─────────────────────────────────────────────────────────────────┤
// │ Offset 4544: gpuInflightCount_          4 bytes (atomic_uint32) │
// │ Offset 4548: poolHandle_                4 bytes (uint32_t)      │
// │ Offset 4552: deferredRelease_           1 byte  (atomic_bool)   │
// │ Offset 4553: [padding]                 55 bytes (對齊到 4608)   │
// └─────────────────────────────────────────────────────────────────┘

// ChunkColumn 总大小
#define CRUST_COLUMN_SIZE 4608

// World 指针 (FFM 不应访问)
#define CRUST_COLUMN_OFFSET_WORLD 0 // World* (8 bytes, FFM skip)

// Bitmask 区域 (注意: 相对于对象起始的偏移量)
#define CRUST_COLUMN_OFFSET_EXISTS_MASK 8    // uint64_t[4]
#define CRUST_COLUMN_OFFSET_NONEMPTY_MASK 40 // uint64_t[4]
#define CRUST_COLUMN_SIZE_BITMASK 32         // 每个 bitmask 32 字节

// Section 句柄数组 (内联，支持跨进程共享内存访问)
#define CRUST_COLUMN_OFFSET_SECTION_HANDLES 72 // uint32_t[256], 1024 bytes
#define CRUST_COLUMN_SECTION_HANDLES_COUNT 256
#define CRUST_COLUMN_SECTION_HANDLES_SIZE 1024

// 坐标区域
#define CRUST_COLUMN_OFFSET_CHUNK_X 1096 // int32_t
#define CRUST_COLUMN_OFFSET_CHUNK_Z 1100 // int32_t

// 统计缓存区域
#define CRUST_COLUMN_OFFSET_SECTION_COUNT 1104   // int16_t
#define CRUST_COLUMN_OFFSET_CACHED_TOP_Y 1106    // int16_t
#define CRUST_COLUMN_OFFSET_CACHED_BOTTOM_Y 1108 // int16_t
#define CRUST_COLUMN_OFFSET_FLAGS 1110           // uint16_t

// 高度图区域 (4种类型，每种256个int16_t)
// 注: alignas(64) 使高度图从 1152 开始，恰好在 64 字节边界
#define CRUST_COLUMN_OFFSET_HEIGHTMAP 1152          // alignas(64), 2048 bytes total
#define CRUST_COLUMN_HEIGHTMAP_STRIDE 512           // 每种类型 512 字节
#define CRUST_COLUMN_HEIGHTMAP_WORLD_SURFACE 1152   // offset
#define CRUST_COLUMN_HEIGHTMAP_MOTION_BLOCKING 1664 // offset
#define CRUST_COLUMN_HEIGHTMAP_OCEAN_FLOOR 2176     // offset
#define CRUST_COLUMN_HEIGHTMAP_MOTION_NO_LEAF 2688  // offset

// Phase A 生成元数据区域
#define CRUST_COLUMN_OFFSET_SURFACE_SECTION_Y 3200 // int8_t[16][16], 256 bytes
#define CRUST_COLUMN_OFFSET_NEEDS_GEN_MASK 3456    // uint64_t[4], 32 bytes
#define CRUST_COLUMN_OFFSET_COMPLETED_MASK 3488    // uint64_t[4], 32 bytes

// VE 轻量化结果 (8 bytes, alignas(8))
// completedMask_(3488) + 32 = 3520，已 8 对齐
#define CRUST_COLUMN_OFFSET_VE_RESULT 3520 // LightweightVEResult (8 bytes)
#define CRUST_COLUMN_VE_RESULT_SIZE 8      // sizeof(LightweightVEResult)

// Cache2D 网格 (704 bytes) - VE 预计算的 11 种 2D 噪声的 4×4 采样
// 包含 7 种标准噪声 + 4 种 Large Biomes 噪声
// veResult_(3520) + 8 = 3528, 对齐到 16 = 3536
#define CRUST_COLUMN_OFFSET_CACHE2D_GRID 3536 // Cache2DGrid (704 bytes)
#define CRUST_COLUMN_CACHE2D_GRID_SIZE 704    // sizeof(Cache2DGrid), alignas(16)

// GPU 缓存槽位 (4 bytes)
// cache2dGrid_(3536) + 704 = 4240
#define CRUST_COLUMN_OFFSET_GPU_CACHE_SLOT 4240 // int32_t (4 bytes)

// Section 状态缓存区域 (调度器专用)
// Java 调度器可通过 FFM 直接读取此连续数组
// gpuCacheSlot_(4240) + 4 = 4244，alignas(64) 对齐到 4288
#define CRUST_COLUMN_OFFSET_SECTION_STATUS 4288 // uint8_t[256], 256 bytes
#define CRUST_COLUMN_SECTION_STATUS_COUNT 256   // 每个 Section 一个字节

// GPU 延遲釋放機制
// sectionStatus_(4288) + 256 = 4544
#define CRUST_COLUMN_OFFSET_GPU_INFLIGHT_COUNT 4544 // atomic<uint32_t> (4 bytes)
#define CRUST_COLUMN_OFFSET_POOL_HANDLE 4548        // uint32_t (4 bytes)

// ============================================================================
// Section 内存布局常量
// ============================================================================
//
// Section 对象大小: 64 bytes
//
// 内存布局图:
// ┌─────────────────────────────────────────────────────────────────┐
// │ Offset 0x00: lod_ (LODHeader)       12 bytes                    │
// │ Offset 0x0C: state_                  1 byte  (SectionState)     │
// │ Offset 0x0D: flags_                  1 byte  (uint8_t)          │
// │ Offset 0x0E: biome_palette_size_     2 bytes (uint16_t)         │
// │ Offset 0x10: data_handle_            4 bytes (uint32_t)         │
// │ Offset 0x14: version_                4 bytes (atomic_uint32_t)  │
// │ Offset 0x18: dominant_biome_id_      2 bytes (uint16_t)         │
// │ Offset 0x1A: generation_status_      1 byte  (GenerationStatus) │
// │ Offset 0x1B: reserved_               1 byte  (uint8_t)          │
// │ Offset 0x1C: unified_complex_id_     4 bytes (uint32_t)         │
// │ Offset 0x20: reserved2_             32 bytes (uint8_t[32])      │
// └─────────────────────────────────────────────────────────────────┘
// 总计: 64 bytes

#define CRUST_SECTION_SIZE 64

// LODHeader (12 bytes at offset 0)
#define CRUST_SECTION_OFFSET_LOD 0x00
#define CRUST_SECTION_LOD_SIZE 12

// 状态和标志
#define CRUST_SECTION_OFFSET_STATE 0x0C              // SectionState enum (1 byte)
#define CRUST_SECTION_OFFSET_FLAGS 0x0D              // uint8_t
#define CRUST_SECTION_OFFSET_BIOME_PALETTE_SIZE 0x0E // uint16_t

// 数据句柄 (仅 INFLATED 状态有效)
#define CRUST_SECTION_OFFSET_DATA_HANDLE 0x10 // uint32_t

// 版本号 (乐观并发)
#define CRUST_SECTION_OFFSET_VERSION 0x14 // atomic_uint32_t

// 生物群系
#define CRUST_SECTION_OFFSET_DOMINANT_BIOME 0x18 // uint16_t

// 生成状态 (关键字段！用于依赖检查)
#define CRUST_SECTION_OFFSET_GENERATION_STATUS 0x1A // GenerationStatus (1 byte)

// 统一复杂数据 ID
#define CRUST_SECTION_OFFSET_UNIFIED_COMPLEX 0x1C // uint32_t

// Section 状态枚举
#define CRUST_SECTION_STATE_EMPTY 0
#define CRUST_SECTION_STATE_LOD_ONLY 1
#define CRUST_SECTION_STATE_UNIFORM 2
#define CRUST_SECTION_STATE_INFLATED 3

// Section 标志位
#define CRUST_SECTION_FLAG_UNSAVED 0x01
#define CRUST_SECTION_FLAG_NEEDS_LIGHT_UPDATE 0x02
#define CRUST_SECTION_FLAG_LIGHT_INITIALIZED 0x04

// ============================================================================
// GenerationStatus 枚举值
// ============================================================================

#define CRUST_GENERATION_STATUS_EMPTY 0
#define CRUST_GENERATION_STATUS_STRUCTURE_STARTS 1
#define CRUST_GENERATION_STATUS_STRUCTURE_REFERENCES 2
// BIOMES 已合并到 NOISE — GPU 一次性处理 biomes + noise
#define CRUST_GENERATION_STATUS_NOISE 3
#define CRUST_GENERATION_STATUS_SURFACE 4
#define CRUST_GENERATION_STATUS_CARVERS 5
#define CRUST_GENERATION_STATUS_FEATURES 6
#define CRUST_GENERATION_STATUS_INITIALIZE_LIGHT 7
#define CRUST_GENERATION_STATUS_LIGHT 8
#define CRUST_GENERATION_STATUS_SPAWN 9
#define CRUST_GENERATION_STATUS_FULL 10

// ============================================================================
// Bitmask 操作辅助常量
// ============================================================================

// 每个 Bitmask 有 4 个 uint64_t，覆盖 256 个 Section
#define CRUST_BITMASK_LONGS 4
#define CRUST_BITMASK_BITS_PER_LONG 64

// Section Y 到索引转换: index = sectionY + 128
#define CRUST_SECTION_Y_OFFSET 128
#define CRUST_SECTION_Y_MIN -128
#define CRUST_SECTION_Y_MAX 127
#define CRUST_SECTION_COUNT 256

// ============================================================================
// 句柄常量
// ============================================================================

#define CRUST_INVALID_SECTION_HANDLE 0xFFFFFFFF
#define CRUST_INVALID_COLUMN_HANDLE 0xFFFFFFFF

// ============================================================================
// Section 索引常量
// ============================================================================

// sectionHandles_[index] = Section 句柄
// index = sectionY + 128 (范围 0~255)
// 内联数组设计，支持跨进程共享内存访问

#endif // CRUST_MEMORY_LAYOUT_H
