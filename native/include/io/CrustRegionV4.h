#pragma once
/**
 * CrustRegionV4.h - Crust V4.1 存储格式
 * 
 * 基于 LMDB 的高性能 Section 级存储，支持：
 * - Section 级随机读写 (支持超大世界高度)
 * - mmap 读取 (通过 LMDB)
 * - ZSTD 高压缩比
 * - 增量保存 (仅保存修改的 Section)
 * 
 * 存储结构：
 * - SectionKey (13B): [S:1][x:4][y:4][z:4] → Section 数据 (含 BlockEntities/Entities)
 * - ChunkMetaKey (9B): [M:1][x:4][z:4] → Heightmaps + sectionMask
 * 
 * 数据头：
 * - SectionDataV4Header (16B): Section 数据头
 * - ChunkMetaV4Header (32B): Chunk 元数据头
 */

#include "CrustLMDB.h"
#include "CrustRegionCompressed.h"  // 复用 CompressionType 等定义
#include "CompressorHelper.h"
#include <cstdint>
#include <vector>

namespace crust {

class World;
class ChunkColumn;
class Section;
class SectionDataPool;
class UnifiedComplexDataStore;
class BlobStore;
class EntityRegistry;
class BlockEntityRegistry;

namespace io {

// ============================================================================
// V4 数据格式定义
// ============================================================================

static constexpr uint32_t CRUST_V4_VERSION = 4;
static constexpr uint32_t CRUST_V4_MAGIC = 0x43525534;  // "CRS4"

/**
 * V4 Section 数据头 (16 bytes)
 * 
 * 用于单 Section 存储，每个 Section 独立压缩
 */
#pragma pack(push, 1)
struct SectionDataV4Header {
    uint32_t magic;              // [0x00] = CRUST_V4_MAGIC
    uint8_t  version;            // [0x04] = 4
    uint8_t  compressionType;    // [0x05] 压缩类型
    uint8_t  flags;              // [0x06] 标志位 (0x01 = has blocks, 0x02 = has light)
    int8_t   sectionY;           // [0x07] Section Y 坐标
    
    uint16_t uncompressedSize;   // [0x08] 未压缩数据大小
    uint16_t compressedSize;     // [0x0A] 压缩后数据大小 (不含 header)
    uint16_t nonEmptyCount;      // [0x0C] 非空方块计数 (LOD)
    uint16_t dominantBiome;      // [0x0E] 主导生物群系
    
    SectionDataV4Header() {
        memset(this, 0, sizeof(*this));
        magic = CRUST_V4_MAGIC;
        version = CRUST_V4_VERSION;
    }
    
    bool isValid() const {
        return magic == CRUST_V4_MAGIC;
    }
};
static_assert(sizeof(SectionDataV4Header) == 16, "SectionDataV4Header must be 16 bytes");
#pragma pack(pop)

/**
 * V4 Chunk 元数据头 (32 bytes)
 * 
 * 用于存储 Chunk 级别的数据（高度图、TickData、结构等）
 */
#pragma pack(push, 1)
struct ChunkMetaV4Header {
    uint32_t magic;              // [0x00] = CRUST_V4_MAGIC
    uint16_t version;            // [0x04] = 4
    uint8_t  compressionType;    // [0x06] 压缩类型
    uint8_t  flags;              // [0x07] 标志位
    
    int32_t  chunkX;             // [0x08]
    int32_t  chunkZ;             // [0x0C]
    
    uint8_t  heightmapFlags;     // [0x10] 高度图存在标志 (0x0F = 全部4种)
    uint8_t  complexDataFlags;   // [0x11] 复杂数据存在标志
    uint8_t  reserved[2];        // [0x12-0x13]
    
    uint32_t uncompressedSize;   // [0x14] 未压缩数据大小
    uint32_t compressedSize;     // [0x18] 压缩后数据大小
    uint32_t sectionMask;        // [0x1C] Section 存在掩码 (哪些 Section 已存储)
    
    ChunkMetaV4Header() {
        memset(this, 0, sizeof(*this));
        magic = CRUST_V4_MAGIC;
        version = CRUST_V4_VERSION;
    }
    
    bool isValid() const {
        return magic == CRUST_V4_MAGIC;
    }
};
static_assert(sizeof(ChunkMetaV4Header) == 32, "ChunkMetaV4Header must be 32 bytes");

#pragma pack(pop)

// ============================================================================
// V4 写入器
// ============================================================================

/**
 * V4 格式写入器配置
 */
struct V4WriterOptions {
    // 默认使用 ZSTD 压缩 (高压缩比，适合 Section 级存储)
    CompressionConfig compression = CompressionConfig::compact();
    int8_t minSectionY = -4;
    int8_t maxSectionY = 19;
    bool includeComplexData = true;
    
    V4WriterOptions() = default;
};

/**
 * V4 格式写入器
 * 
 * 使用 thread_local 缓冲压缩 + 精确大小写入
 * (放弃 MDB_RESERVE，因为预留空间无法缩小会造成空间浪费)
 */
class CrustRegionV4Writer {
public:
    explicit CrustRegionV4Writer(CrustDatabase* db, 
                                  const V4WriterOptions& options = V4WriterOptions());
    ~CrustRegionV4Writer() = default;
    
    /**
     * 写入单个 Chunk (使用 Section 级存储)
     * 内部调用 writeSectionAt() + writeChunkMeta()
     */
    bool writeChunk(ChunkColumn* chunk);
    
    /**
     * 从 World 批量写入
     * @return 写入的 chunk 数量
     */
    int writeFromWorld(World* world, int32_t minCx, int32_t minCz, int32_t maxCx, int32_t maxCz);
    
    /**
     * 写入单个 Section (压缩后存储)
     * @param section Section 指针
     * @param cx Chunk X 坐标 (= Section X)
     * @param sy Section Y 坐标
     * @param cz Chunk Z 坐标 (= Section Z)
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @param complexStore UnifiedComplexDataStore 引用（从 World::getContext() 获取）
     * @param blobStore BlobStore 引用（从 World::getContext() 获取）
     * @param entityRegistry EntityRegistry 引用（从 World::getContext() 获取）
     * @param blockEntityRegistry BlockEntityRegistry 引用（从 World::getContext() 获取）
     * @return true if success
     */
    bool writeSectionAt(Section* section, int32_t cx, int8_t sy, int32_t cz, 
                        SectionDataPool& pool, UnifiedComplexDataStore& complexStore, 
                        BlobStore& blobStore, EntityRegistry& entityRegistry,
                        BlockEntityRegistry& blockEntityRegistry);
    
    /**
     * 批量写入单个 Chunk 的所有脏 Section
     * 保存成功后会通过 World::markSectionClean 清除脏标记
     * @param chunk Chunk 指针
     * @param world World 指针 (用于清除脏标记)
     * @return 写入的 Section 数量
     */
    int writeDirtySections(ChunkColumn* chunk, World* world = nullptr);
    
    /**
     * 写入 Chunk 元数据 (高度图、sectionMask 等)
     * @param chunk Chunk 指针
     * @return true if success
     */
    bool writeChunkMeta(ChunkColumn* chunk);
    
    /**
     * 写入 Section Header (无压缩，mmap 直接访问)
     * 存储: LODHeader (12B) + state/flags (4B) + biome info (4B) + reserved (32B) = 52B
     * @param section Section 指针
     * @param cx Chunk X 坐标
     * @param sy Section Y 坐标
     * @param cz Chunk Z 坐标
     * @return true if success
     */
    bool writeSectionHeader(Section* section, int32_t cx, int8_t sy, int32_t cz);
    
private:
    CrustDatabase* db_;
    V4WriterOptions options_;
    
    // Section 级别序列化
    bool serializeSection(std::vector<uint8_t>& buffer, Section* section, SectionDataPool& pool,
                          UnifiedComplexDataStore& complexStore, BlobStore& blobStore,
                          EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry);
    bool serializeChunkMeta(std::vector<uint8_t>& buffer, ChunkColumn* chunk);
    bool serializeSectionHeader(std::vector<uint8_t>& buffer, Section* section);
};

// ============================================================================
// V4 读取器
// ============================================================================

/**
 * V4 读取器配置
 */
struct V4ReaderOptions {
    int8_t minSectionY = -4;
    int8_t maxSectionY = 19;
    
    V4ReaderOptions() = default;
};

/**
 * V4 格式读取器
 * 
 * 使用 Section 级存储，支持随机读写
 */
class CrustRegionV4Reader {
public:
    explicit CrustRegionV4Reader(CrustDatabase* db, 
                                  const V4ReaderOptions& options = V4ReaderOptions());
    ~CrustRegionV4Reader() = default;
    
    /**
     * 加载 Chunk 到 World
     * 读取 ChunkMeta + 各个 Section
     */
    bool loadChunkToWorld(World* world, int32_t cx, int32_t cz);
    
    /**
     * 检查 Chunk 是否存在 (通过 ChunkMeta)
     */
    bool chunkExists(int32_t cx, int32_t cz);
    
    /**
     * 读取单个 Section 数据指针 (零拷贝)
     * @param outData 输出压缩数据指针
     * @param outSize 输出压缩数据大小
     * @return true if exists
     */
    bool getSectionDataPtr(int32_t sx, int32_t sy, int32_t sz,
                           const uint8_t** outData, size_t* outSize);
    
    /**
     * 读取并解压 Section 数据
     * @param section 目标 Section (必须预先分配)
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @param complexStore UnifiedComplexDataStore 引用（从 World::getContext() 获取）
     * @param blobStore BlobStore 引用（从 World::getContext() 获取）
     * @param entityRegistry EntityRegistry 引用（从 World::getContext() 获取）
     * @param blockEntityRegistry BlockEntityRegistry 引用（从 World::getContext() 获取）
     * @return true if success
     */
    bool loadSection(int32_t sx, int32_t sy, int32_t sz, Section* section, 
                     SectionDataPool& pool, UnifiedComplexDataStore& complexStore,
                     BlobStore& blobStore, EntityRegistry& entityRegistry,
                     BlockEntityRegistry& blockEntityRegistry);
    
    /**
     * 检查 Section 是否存在
     */
    bool sectionExists(int32_t sx, int32_t sy, int32_t sz);
    
    /**
     * 读取 Chunk 元数据 (零拷贝)
     * @param outData 输出压缩数据指针
     * @param outSize 输出压缩数据大小
     */
    bool getChunkMetaPtr(int32_t cx, int32_t cz,
                         const uint8_t** outData, size_t* outSize);
    
    /**
     * 加载 Chunk 元数据到 ChunkColumn
     * @param chunk 目标 Chunk
     */
    bool loadChunkMeta(int32_t cx, int32_t cz, ChunkColumn* chunk);
    
    /**
     * 加载 Section Header (无压缩，mmap 直接访问)
     * @param section 目标 Section
     * @return true if success
     */
    bool loadSectionHeader(int32_t sx, int32_t sy, int32_t sz, Section* section);
    
    /**
     * 检查 Section Header 是否存在
     */
    bool sectionHeaderExists(int32_t sx, int32_t sy, int32_t sz);
    
private:
    CrustDatabase* db_;
    V4ReaderOptions options_;
    
    // Section 级别解析
    bool parseSectionData(const uint8_t* compressedData, size_t compressedSize,
                          Section* section, SectionDataPool& pool,
                          UnifiedComplexDataStore& complexStore, BlobStore& blobStore,
                          EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry);
    bool parseChunkMetaData(const uint8_t* compressedData, size_t compressedSize,
                            ChunkColumn* chunk);
    bool parseSectionHeader(const uint8_t* data, size_t size, Section* section);
};

// ============================================================================
// V4 数据库管理器
// ============================================================================

/**
 * V4 数据库管理器
 * 
 * 管理一个世界的所有 chunk 数据
 */
class CrustDatabaseV4 {
public:
    CrustDatabaseV4();
    ~CrustDatabaseV4();
    
    /**
     * 打开数据库
     * @param path 数据库目录 (如 world/crust_v4)
     */
    bool open(const std::string& path, const LMDBOptions& options = LMDBOptions());
    
    /**
     * 关闭数据库
     */
    void close();
    
    bool isOpen() const { return db_.isOpen(); }
    
    /**
     * 获取写入器
     */
    CrustRegionV4Writer getWriter(const V4WriterOptions& options = V4WriterOptions());
    
    /**
     * 获取读取器
     */
    CrustRegionV4Reader getReader();
    
    /**
     * 直接访问底层数据库
     */
    CrustDatabase& database() { return db_; }
    
    /**
     * 同步到磁盘
     */
    bool sync(bool force = false) { return db_.sync(force); }
    
    /**
     * 获取统计信息
     */
    CrustDatabase::Stats getStats() { return db_.getStats(); }
    
private:
    CrustDatabase db_;
    std::string path_;
};

} // namespace io
} // namespace crust
