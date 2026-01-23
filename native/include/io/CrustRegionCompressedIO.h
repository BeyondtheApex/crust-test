#pragma once
/**
 * CrustRegionCompressedIO - 压缩区域文件读写器
 *
 * 特点:
 * - 写入: 流式追加 + LZ4/Zstd 压缩
 * - 读取: mmap + 按需解压
 */

#include "CrustRegionCompressed.h"
#include "CompressorHelper.h"
#include "memory/SectionData.h"
#include <string>
#include <vector>
#include <unordered_map>
#include <functional>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crust
{

  class World;
  class ChunkColumn;
  class Section;
  class SectionDataPool;
  class BlobStore;
  class ContainerPagePool;
  class UnifiedComplexDataStore;
  class EntityRegistry;
  class BlockEntityRegistry;

  namespace io
  {

    // ============================================================================
    // Writer - 流式压缩写入
    // ============================================================================

    /**
     * 压缩区域文件写入器
     */
    class CrustRegionCompressedWriter
    {
    public:
      struct Options
      {
        CompressionConfig compression;
        int8_t minSectionY;
        int8_t maxSectionY;
        bool includeComplexData;

        Options() : compression(CompressionConfig::balanced()), minSectionY(-4), maxSectionY(19), includeComplexData(true) {}
      };

      CrustRegionCompressedWriter(const std::string &path, const Options &options = Options());
      ~CrustRegionCompressedWriter();

      // 禁止复制
      CrustRegionCompressedWriter(const CrustRegionCompressedWriter &) = delete;
      CrustRegionCompressedWriter &operator=(const CrustRegionCompressedWriter &) = delete;

      /**
       * 从 World 写入指定范围的区块
       * @return 写入的区块数量
       */
      int writeFromWorld(World *world, int minCx, int minCz, int maxCx, int maxCz);

      /**
       * 写入单个区块
       */
      bool writeChunk(ChunkColumn *chunk);

      /**
       * 完成写入 (写入索引表并更新头部)
       */
      void finish();

      uint32_t getChunkCount() const { return static_cast<uint32_t>(entries_.size()); }
      uint64_t getDataSize() const { return dataSize_; }

    private:
      std::string path_;
      Options options_;
      FILE *file_ = nullptr;

      RegionHeaderV3 header_;
      std::vector<ChunkIndexEntry> entries_;

      uint64_t dataOffset_ = HEADER_SIZE; // 数据从 4KB 后开始
      uint64_t dataSize_ = 0;

      // ===== 复杂数据存储 =====
      std::vector<SectionComplexIndex> complexIndices_; // 复杂数据索引
      std::vector<uint8_t> complexPool_;                // 复杂数据池
      uint32_t complexFlags_ = 0;                       // 存在哪些类型的复杂数据

      // 序列化单个区块到字节
      std::vector<uint8_t> serializeChunk(ChunkColumn *chunk);

      // 序列化 Section 到字节流
      void serializeSection(std::vector<uint8_t> &buffer, Section *section, int8_t sectionY, SectionDataPool &pool);

      // 序列化 Section 复杂数据
      void serializeSectionComplexData(Section *section, int32_t chunkX, int32_t chunkZ, int8_t sectionY,
                                       UnifiedComplexDataStore &complexStore, ContainerPagePool &containerPool, BlobStore &blobStore,
                                       EntityRegistry &entityRegistry, BlockEntityRegistry &blockEntityRegistry);
    };

    // ============================================================================
    // Reader - mmap + 解压读取
    // ============================================================================

    /**
     * 压缩区域文件读取器
     *
     * 使用 mmap 映射文件，按需解压区块
     */
    class CrustRegionCompressedReader
    {
    public:
      explicit CrustRegionCompressedReader(const std::string &path);
      ~CrustRegionCompressedReader();

      // 禁止复制
      CrustRegionCompressedReader(const CrustRegionCompressedReader &) = delete;
      CrustRegionCompressedReader &operator=(const CrustRegionCompressedReader &) = delete;

      bool isValid() const { return mapped_ != nullptr && header_ != nullptr; }

      const RegionHeaderV3 *getHeader() const { return header_; }

      /**
       * 获取区块索引条目
       */
      const ChunkIndexEntry *getChunkEntry(int32_t chunkX, int32_t chunkZ) const;

      /**
       * 解压区块数据到缓冲区
       * @param chunkX 区块 X 坐标
       * @param chunkZ 区块 Z 坐标
       * @return 解压后的数据，失败返回空 vector
       */
      std::vector<uint8_t> decompressChunk(int32_t chunkX, int32_t chunkZ) const;

      /**
       * 加载区块到 World
       */
      bool loadChunkToWorld(World *world, int32_t chunkX, int32_t chunkZ,
                            int offsetX = 0, int offsetZ = 0) const;

      /**
       * 加载整个区域到 World
       * @return 加载的区块数量
       */
      int loadToWorld(World *world, int offsetX = 0, int offsetZ = 0) const;

      /**
       * 遍历所有区块
       */
      void forEachChunk(std::function<void(const ChunkIndexEntry &)> callback) const;

      /**
       * 获取压缩统计
       */
      struct Stats
      {
        uint32_t chunkCount;
        uint64_t compressedSize;
        uint64_t uncompressedSize;
        double compressionRatio;
      };
      Stats getStats() const;

      /**
       * 检查是否有复杂数据
       */
      bool hasComplexData() const { return header_ && header_->hasComplexData(); }

      /**
       * 加载指定区块的复杂数据到 World
       * @param world 目标世界
       * @param chunkX 区块 X 坐标
       * @param chunkZ 区块 Z 坐标
       * @return 成功加载的复杂数据类型数量
       */
      int loadComplexDataToChunk(World *world, int32_t chunkX, int32_t chunkZ) const;

    private:
      std::string path_;

#ifdef _WIN32
      HANDLE fileHandle_ = INVALID_HANDLE_VALUE;
      HANDLE mappingHandle_ = nullptr;
#else
      int fd_ = -1;
#endif

      void *mapped_ = nullptr;
      size_t mappedSize_ = 0;

      // 快速访问指针
      const RegionHeaderV3 *header_ = nullptr;
      const ChunkIndexEntry *indexTable_ = nullptr;
      const uint8_t *dataPtr_ = nullptr;

      // ===== 复杂数据访问指针 =====
      const SectionComplexIndex *complexIndexTable_ = nullptr;
      const uint8_t *complexPoolPtr_ = nullptr;

      // 复杂数据查找缓存 (坐标+sectionY+类型 -> 索引位置)
      // key = (cx << 40) | (cz << 16) | (sectionY << 8) | dataType
      mutable std::unordered_map<uint64_t, uint32_t> complexIndexCache_;

      // 索引查找缓存 (坐标 -> 条目索引)
      mutable std::unordered_map<uint64_t, int> indexCache_;

      // 计算坐标的哈希键
      static uint64_t coordKey(int32_t cx, int32_t cz)
      {
        return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) |
               static_cast<uint32_t>(cz);
      }

      // 计算复杂数据索引的哈希键
      static uint64_t complexKey(int32_t cx, int32_t cz, int8_t sy, uint8_t dataType)
      {
        return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 40) |
               (static_cast<uint64_t>(static_cast<uint32_t>(cz)) << 16) |
               (static_cast<uint64_t>(static_cast<uint8_t>(sy)) << 8) |
               static_cast<uint64_t>(dataType);
      }

      // 反序列化区块
      bool deserializeChunk(World *world, const std::vector<uint8_t> &data,
                            int32_t targetCx, int32_t targetCz) const;

      // 反序列化复杂数据到 Section
      bool deserializeComplexDataToSection(World *world, Section *section, int32_t chunkX, int32_t chunkZ,
                                           int8_t sectionY) const;

      // 解压复杂数据块
      std::vector<uint8_t> decompressComplexBlock(const SectionComplexIndex &index) const;
    };

  } // namespace io
} // namespace crust
