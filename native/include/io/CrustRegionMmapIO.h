#pragma once
/**
 * CrustRegionMmapIO - mmap 区域文件读写器
 *
 * 读取时使用 mmap 直接映射，无需反序列化
 * 写入时构建 mmap 友好的布局
 */

#include "CrustRegionMmap.h"
#include "memory/SectionData.h"
#include "memory/ComplexDataConstants.h" // ComplexDataType
#include <string>
#include <vector>
#include <memory>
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

  // 前向声明
  class World;
  class ChunkColumn;
  class Section;
  class SectionDataPool;
  class BlobStore;
  class UnifiedComplexDataStore;
  class BlockEntityRegistry;

  namespace io
  {

    /**
     * Mmap 区域文件写入器
     *
     * 收集区块数据，按 mmap 友好格式写入
     */
    class CrustRegionMmapWriter
    {
    public:
      struct Options
      {
        int8_t minSectionY;
        int8_t maxSectionY;
        bool includeComplexData; // 包含 NBT/Entity
        bool includeHeightmaps;

        Options() : minSectionY(-4), maxSectionY(19), includeComplexData(true), includeHeightmaps(true) {}
      };

      CrustRegionMmapWriter(const std::string &path, const Options &options = Options());
      ~CrustRegionMmapWriter();

      // 禁止复制
      CrustRegionMmapWriter(const CrustRegionMmapWriter &) = delete;
      CrustRegionMmapWriter &operator=(const CrustRegionMmapWriter &) = delete;

      /**
       * 从 World 导出指定范围的区块
       */
      int writeFromWorld(World *world, int minCx, int minCz, int maxCx, int maxCz);

      /**
       * 写入单个区块
       */
      bool writeChunk(ChunkColumn *chunk);

      /**
       * 完成写入
       */
      void finish();

      uint32_t getChunkCount() const { return chunkCount_; }

    private:
      std::string path_;
      Options options_;
      FILE *file_ = nullptr;

      // 收集的数据
      std::vector<ChunkDirEntry> chunkEntries_;
      std::vector<uint8_t> sectionPool_;
      std::vector<uint8_t> complexPool_;
      std::vector<ComplexDataIndex> complexIndices_;

      uint32_t chunkCount_ = 0;
      uint32_t sectionCount_ = 0;
      int32_t minChunkX_ = 0, minChunkZ_ = 0;
      int32_t maxChunkX_ = 0, maxChunkZ_ = 0;

      // 写入 Section 到池
      void writeSectionToPool(Section *section, int8_t sectionY, SectionDataPool &pool, BlobStore &blobStore, UnifiedComplexDataStore &complexStore, BlockEntityRegistry &blockEntityRegistry);

      // 写入复杂数据
      void writeComplexData(uint32_t complexId, int32_t chunkX, int32_t chunkZ, int8_t sectionY);
    };

    /**
     * Mmap 区域文件读取器
     *
     * 使用 mmap 直接映射文件，Section 可零拷贝访问
     */
    class CrustRegionMmapReader
    {
    public:
      explicit CrustRegionMmapReader(const std::string &path);
      ~CrustRegionMmapReader();

      // 禁止复制
      CrustRegionMmapReader(const CrustRegionMmapReader &) = delete;
      CrustRegionMmapReader &operator=(const CrustRegionMmapReader &) = delete;

      bool isValid() const { return mapped_ != nullptr; }

      const RegionFileHeader *getHeader() const { return header_; }

      /**
       * 获取区块目录条目
       */
      const ChunkDirEntry *getChunkEntry(int32_t chunkX, int32_t chunkZ) const;

      /**
       * 直接获取文件中的 Section 数据 (零拷贝, 只读)
       * 返回的是 FileSectionData，布局与 SectionData 类似但不完全相同
       */
      const FileSectionData *getFileSectionData(int32_t chunkX, int32_t chunkZ, int8_t sectionY) const;

      /**
       * 安全地加载 Section 数据到目标 SectionData
       * 处理 FileSectionData 和 SectionData 之间的差异
       * @return true 如果加载成功
       */
      bool loadSectionData(SectionData *dest, int32_t chunkX, int32_t chunkZ, int8_t sectionY) const;

      /**
       * 获取 Section 的 LODHeader
       */
      const LODHeader *getLODHeader(int32_t chunkX, int32_t chunkZ, int8_t sectionY) const;

      /**
       * 获取复杂数据
       */
      const void *getComplexData(int32_t chunkX, int32_t chunkZ, int8_t sectionY,
                                 ComplexDataType type, uint32_t *outSize = nullptr) const;

      /**
       * 加载区域到 World
       */
      int loadToWorld(World *world, int offsetX = 0, int offsetZ = 0);

      /**
       * 遍历所有区块
       */
      void forEachChunk(std::function<void(const ChunkDirEntry &)> callback) const;

      /**
       * 遍历所有 Section (使用 FileSectionData)
       */
      void forEachSection(std::function<void(int32_t cx, int32_t cz, int8_t sy,
                                             const FileSectionData *)>
                              callback) const;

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
      const RegionFileHeader *header_ = nullptr;
      const ChunkDirEntry *chunkDir_ = nullptr;
      const uint8_t *sectionPool_ = nullptr;
      const uint8_t *complexPool_ = nullptr;
      const ComplexDataIndex *complexIndex_ = nullptr;

      // 计算区块在目录中的索引
      int getChunkDirIndex(int32_t chunkX, int32_t chunkZ) const;
    };

  } // namespace io
} // namespace crust
