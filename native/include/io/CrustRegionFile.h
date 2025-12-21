#pragma once
/**
 * CrustRegionFile - 区域文件读写器
 * 
 * 支持:
 * - 从游戏转储区块到文件
 * - 从文件加载区块用于测试
 * - 弹性面积，任意矩形区域
 */

#include "CrustRegionFormat.h"
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <unordered_map>

namespace crust {

// 前向声明
class ChunkColumn;
class Section;

namespace io {

/**
 * 区块数据的序列化表示
 * 用于在不依赖 ChunkColumn 的情况下传输数据
 */
struct SerializedChunk {
    int32_t chunkX;
    int32_t chunkZ;
    
    // Section 数据 (按 Y 从低到高排序)
    struct SectionData {
        int8_t sectionY;
        uint16_t flags;          // SectionDataFlags
        std::vector<uint8_t> blockData;  // 8192 bytes if present
        std::vector<uint8_t> lightData;  // 4096 bytes if present
        
        // LOD Header (12 bytes) - 与 LODHeader.h 一致
        uint16_t dominantBlockId;
        uint16_t nonEmptyCount;   // 2 bytes
        uint16_t tickingCount;    // 2 bytes
        uint16_t fluidCount;      // 2 bytes
        uint8_t  averageLight;
        uint8_t  physicsMask;
        uint8_t  roughness;
        uint8_t  uniformLight;
    };
    std::vector<SectionData> sections;
    
    // 高度图 (可选)
    uint8_t heightmapFlags = 0;
    std::vector<int16_t> motionBlocking;          // 256 entries
    std::vector<int16_t> motionBlockingNoLeaves;  // 256 entries
    std::vector<int16_t> oceanFloor;              // 256 entries
    std::vector<int16_t> worldSurface;            // 256 entries
};

/**
 * CrustRegionWriter - 写入区域文件
 */
class CrustRegionWriter {
public:
    /**
     * 创建新的区域文件
     * @param path 文件路径
     * @param minX, minZ 最小区块坐标
     * @param maxX, maxZ 最大区块坐标
     * @param minSectionY, maxSectionY section Y 范围 (如 -4 到 19)
     * @param compression 压缩类型
     */
    CrustRegionWriter(const std::string& path,
                      int32_t minX, int32_t minZ,
                      int32_t maxX, int32_t maxZ,
                      int8_t minSectionY = -4, int8_t maxSectionY = 19,
                      CompressionType compression = CompressionType::NONE);
    
    ~CrustRegionWriter();
    
    // 禁止复制
    CrustRegionWriter(const CrustRegionWriter&) = delete;
    CrustRegionWriter& operator=(const CrustRegionWriter&) = delete;
    
    /**
     * 写入一个区块
     * @param chunk 序列化的区块数据
     * @return 成功返回 true
     */
    bool writeChunk(const SerializedChunk& chunk);
    
    /**
     * 完成写入并关闭文件
     * 必须调用此方法以确保数据写入完成
     */
    void finish();
    
    /**
     * 获取已写入的区块数量
     */
    uint32_t getChunkCount() const { return static_cast<uint32_t>(entries_.size()); }
    
private:
    std::string path_;
    FILE* file_ = nullptr;
    FileHeader header_;
    std::vector<ChunkEntry> entries_;
    bool finished_ = false;
    
    // 序列化区块数据到缓冲区
    std::vector<uint8_t> serializeChunkData(const SerializedChunk& chunk);
    
    // 压缩数据
    std::vector<uint8_t> compress(const std::vector<uint8_t>& data);
    
    // 计算 CRC32
    uint32_t calculateCRC32(const uint8_t* data, size_t size);
};

/**
 * CrustRegionReader - 读取区域文件
 */
class CrustRegionReader {
public:
    /**
     * 打开区域文件
     * @param path 文件路径
     */
    explicit CrustRegionReader(const std::string& path);
    
    ~CrustRegionReader();
    
    // 禁止复制
    CrustRegionReader(const CrustRegionReader&) = delete;
    CrustRegionReader& operator=(const CrustRegionReader&) = delete;
    
    /**
     * 检查文件是否有效
     */
    bool isValid() const { return valid_; }
    
    /**
     * 获取文件头
     */
    const FileHeader& getHeader() const { return header_; }
    
    /**
     * 获取所有区块索引
     */
    const std::vector<ChunkEntry>& getChunkEntries() const { return entries_; }
    
    /**
     * 检查区块是否存在
     */
    bool hasChunk(int32_t chunkX, int32_t chunkZ) const;
    
    /**
     * 读取指定区块
     * @param chunkX, chunkZ 区块坐标
     * @return 区块数据，如果不存在返回空
     */
    std::unique_ptr<SerializedChunk> readChunk(int32_t chunkX, int32_t chunkZ);
    
    /**
     * 遍历所有区块
     * @param callback 对每个区块调用的回调函数
     */
    void forEachChunk(std::function<void(const SerializedChunk&)> callback);
    
private:
    std::string path_;
    FILE* file_ = nullptr;
    FileHeader header_;
    std::vector<ChunkEntry> entries_;
    bool valid_ = false;
    
    // 坐标到索引的映射，用于快速查找
    std::unordered_map<uint64_t, size_t> chunkIndex_;
    
    // 读取并解压区块数据
    std::unique_ptr<SerializedChunk> readChunkData(const ChunkEntry& entry);
    
    // 解压数据
    std::vector<uint8_t> decompress(const std::vector<uint8_t>& data, 
                                    CompressionType type);
    
    // 反序列化区块数据
    std::unique_ptr<SerializedChunk> deserializeChunkData(
        const std::vector<uint8_t>& data,
        int32_t chunkX, int32_t chunkZ);
    
    // 坐标打包为 key
    static uint64_t packCoord(int32_t x, int32_t z) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(z)) << 32) |
               static_cast<uint64_t>(static_cast<uint32_t>(x));
    }
};

} // namespace io
} // namespace crust
