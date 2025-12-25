/**
 * CrustRegionFile.cpp - 区域文件读写实现
 */

#include "io/CrustRegionFile.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

namespace crust {
namespace io {

// ============================================================================
// CRC32 实现 (使用标准多项式 0xEDB88320)
// ============================================================================

static uint32_t crc32_table[256];
static bool crc32_table_initialized = false;

static void init_crc32_table() {
    if (crc32_table_initialized) return;
    
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320 ^ (c >> 1)) : (c >> 1);
        }
        crc32_table[i] = c;
    }
    crc32_table_initialized = true;
}

static uint32_t compute_crc32(const uint8_t* data, size_t size) {
    init_crc32_table();
    
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < size; i++) {
        crc = crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFF;
}

// ============================================================================
// 辅助函数 - 字节序列化
// ============================================================================

class ByteWriter {
public:
    std::vector<uint8_t>& buffer;
    
    explicit ByteWriter(std::vector<uint8_t>& buf) : buffer(buf) {}
    
    void writeU8(uint8_t v) { buffer.push_back(v); }
    void writeI8(int8_t v) { buffer.push_back(static_cast<uint8_t>(v)); }
    
    void writeU16(uint16_t v) {
        buffer.push_back(v & 0xFF);
        buffer.push_back((v >> 8) & 0xFF);
    }
    
    void writeI16(int16_t v) { writeU16(static_cast<uint16_t>(v)); }
    
    void writeU32(uint32_t v) {
        buffer.push_back(v & 0xFF);
        buffer.push_back((v >> 8) & 0xFF);
        buffer.push_back((v >> 16) & 0xFF);
        buffer.push_back((v >> 24) & 0xFF);
    }
    
    void writeI32(int32_t v) { writeU32(static_cast<uint32_t>(v)); }
    
    void writeU64(uint64_t v) {
        writeU32(static_cast<uint32_t>(v));
        writeU32(static_cast<uint32_t>(v >> 32));
    }
    
    void writeBytes(const uint8_t* data, size_t size) {
        buffer.insert(buffer.end(), data, data + size);
    }
    
    void writeBytes(const std::vector<uint8_t>& data) {
        buffer.insert(buffer.end(), data.begin(), data.end());
    }
};

class ByteReader {
public:
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    
    ByteReader(const uint8_t* d, size_t s) : data(d), size(s) {}
    
    bool hasMore() const { return pos < size; }
    size_t remaining() const { return size - pos; }
    
    uint8_t readU8() {
        if (pos >= size) throw std::runtime_error("ByteReader: underflow");
        return data[pos++];
    }
    
    int8_t readI8() { return static_cast<int8_t>(readU8()); }
    
    uint16_t readU16() {
        uint16_t v = readU8();
        v |= static_cast<uint16_t>(readU8()) << 8;
        return v;
    }
    
    int16_t readI16() { return static_cast<int16_t>(readU16()); }
    
    uint32_t readU32() {
        uint32_t v = readU8();
        v |= static_cast<uint32_t>(readU8()) << 8;
        v |= static_cast<uint32_t>(readU8()) << 16;
        v |= static_cast<uint32_t>(readU8()) << 24;
        return v;
    }
    
    int32_t readI32() { return static_cast<int32_t>(readU32()); }
    
    uint64_t readU64() {
        uint64_t lo = readU32();
        uint64_t hi = readU32();
        return lo | (hi << 32);
    }
    
    void readBytes(uint8_t* out, size_t count) {
        if (pos + count > size) throw std::runtime_error("ByteReader: underflow");
        std::memcpy(out, data + pos, count);
        pos += count;
    }
    
    std::vector<uint8_t> readBytes(size_t count) {
        std::vector<uint8_t> result(count);
        readBytes(result.data(), count);
        return result;
    }
    
    void skip(size_t count) {
        if (pos + count > size) throw std::runtime_error("ByteReader: underflow");
        pos += count;
    }
};

// ============================================================================
// CrustRegionWriter 实现
// ============================================================================

CrustRegionWriter::CrustRegionWriter(
    const std::string& path,
    int32_t minX, int32_t minZ,
    int32_t maxX, int32_t maxZ,
    int8_t minSectionY, int8_t maxSectionY,
    CompressionType compression)
    : path_(path)
{
    // 初始化文件头
    header_.min_x = minX;
    header_.min_z = minZ;
    header_.max_x = maxX;
    header_.max_z = maxZ;
    header_.min_section_y = minSectionY;
    header_.max_section_y = maxSectionY;
    header_.setCompression(compression);
    header_.chunk_count = 0;  // 稍后更新
    
    // 打开文件
#ifdef _WIN32
    fopen_s(&file_, path.c_str(), "wb");
#else
    file_ = fopen(path.c_str(), "wb");
#endif
    
    if (!file_) {
        throw std::runtime_error("Failed to create file: " + path);
    }
    
    // 写入占位的文件头（稍后更新）
    fwrite(&header_, sizeof(FileHeader), 1, file_);
}

CrustRegionWriter::~CrustRegionWriter() {
    if (!finished_ && file_) {
        finish();
    }
}

bool CrustRegionWriter::writeChunk(const SerializedChunk& chunk) {
    if (finished_ || !file_) return false;
    
    // 验证坐标范围
    if (chunk.chunkX < header_.min_x || chunk.chunkX > header_.max_x ||
        chunk.chunkZ < header_.min_z || chunk.chunkZ > header_.max_z) {
        return false;
    }
    
    // 序列化区块数据
    std::vector<uint8_t> rawData = serializeChunkData(chunk);
    
    // 压缩
    std::vector<uint8_t> compressedData = compress(rawData);
    
    // 获取当前文件位置
    long currentPos = ftell(file_);
    
    // 创建索引条目
    ChunkEntry entry(chunk.chunkX, chunk.chunkZ);
    entry.file_offset = static_cast<uint64_t>(currentPos);
    entry.compressed_size = static_cast<uint32_t>(compressedData.size());
    entry.crc32 = calculateCRC32(compressedData.data(), compressedData.size());
    
    entries_.push_back(entry);
    
    // 写入数据
    fwrite(compressedData.data(), 1, compressedData.size(), file_);
    
    return true;
}

void CrustRegionWriter::finish() {
    if (finished_ || !file_) return;
    
    // 获取数据结束位置
    long dataEnd = ftell(file_);
    
    // 排序索引条目
    std::sort(entries_.begin(), entries_.end());
    
    // 写入索引表
    fwrite(entries_.data(), sizeof(ChunkEntry), entries_.size(), file_);
    
    // 更新文件头
    header_.chunk_count = static_cast<uint32_t>(entries_.size());
    
    // 写入索引表偏移到文件头 (利用 reserved 字段的前 8 字节)
    uint64_t indexOffset = static_cast<uint64_t>(dataEnd);
    std::memcpy(header_.reserved, &indexOffset, sizeof(uint64_t));
    
    // 回到开头更新文件头
    fseek(file_, 0, SEEK_SET);
    fwrite(&header_, sizeof(FileHeader), 1, file_);
    
    fclose(file_);
    file_ = nullptr;
    finished_ = true;
}

std::vector<uint8_t> CrustRegionWriter::serializeChunkData(const SerializedChunk& chunk) {
    std::vector<uint8_t> buffer;
    buffer.reserve(64 * 1024);  // 预留 64KB
    
    ByteWriter writer(buffer);
    
    // 1. ChunkDataHeader
    ChunkDataHeader header;
    for (const auto& sec : chunk.sections) {
        header.setSection(sec.sectionY, header_.min_section_y);
    }
    header.heightmap_flags = chunk.heightmapFlags;
    
    // 计算高度图大小
    uint16_t hmSize = 0;
    if (chunk.heightmapFlags & REGION_HM_MOTION_BLOCKING) hmSize += REGION_HEIGHTMAP_SIZE;
    if (chunk.heightmapFlags & REGION_HM_MOTION_BLOCKING_NO_LEAVES) hmSize += REGION_HEIGHTMAP_SIZE;
    if (chunk.heightmapFlags & REGION_HM_OCEAN_FLOOR) hmSize += REGION_HEIGHTMAP_SIZE;
    if (chunk.heightmapFlags & REGION_HM_WORLD_SURFACE) hmSize += REGION_HEIGHTMAP_SIZE;
    header.heightmap_size = hmSize;
    
    writer.writeU64(header.section_mask);
    writer.writeU16(header.heightmap_size);
    writer.writeU8(header.heightmap_flags);
    for (int i = 0; i < 5; i++) writer.writeU8(0);  // reserved
    
    // 2. 高度图
    auto writeHeightmap = [&](const std::vector<int16_t>& hm) {
        for (int16_t v : hm) {
            writer.writeI16(v);
        }
    };
    
    if ((chunk.heightmapFlags & REGION_HM_MOTION_BLOCKING) && 
        chunk.motionBlocking.size() == 256) {
        writeHeightmap(chunk.motionBlocking);
    }
    if ((chunk.heightmapFlags & REGION_HM_MOTION_BLOCKING_NO_LEAVES) && 
        chunk.motionBlockingNoLeaves.size() == 256) {
        writeHeightmap(chunk.motionBlockingNoLeaves);
    }
    if ((chunk.heightmapFlags & REGION_HM_OCEAN_FLOOR) && 
        chunk.oceanFloor.size() == 256) {
        writeHeightmap(chunk.oceanFloor);
    }
    if ((chunk.heightmapFlags & REGION_HM_WORLD_SURFACE) && 
        chunk.worldSurface.size() == 256) {
        writeHeightmap(chunk.worldSurface);
    }
    
    // 3. Sections (按 Y 排序)
    std::vector<SerializedChunk::SectionData> sortedSections = chunk.sections;
    std::sort(sortedSections.begin(), sortedSections.end(),
              [](const auto& a, const auto& b) { return a.sectionY < b.sectionY; });
    
    for (const auto& sec : sortedSections) {
        // Section Header
        writer.writeU16(sec.flags);
        
        // Block Data
        if (sec.flags & SECTION_FLAG_HAS_BLOCKS) {
            if (sec.blockData.size() == SERIALIZED_BLOCK_DATA_SIZE) {
                writer.writeBytes(sec.blockData);
            } else {
                // 填充零
                std::vector<uint8_t> zeros(SERIALIZED_BLOCK_DATA_SIZE, 0);
                writer.writeBytes(zeros);
            }
        }
        
        // Light Data
        if (sec.flags & SECTION_FLAG_HAS_LIGHT) {
            if (sec.lightData.size() == SERIALIZED_LIGHT_DATA_SIZE) {
                writer.writeBytes(sec.lightData);
            } else {
                std::vector<uint8_t> zeros(SERIALIZED_LIGHT_DATA_SIZE, 0);
                writer.writeBytes(zeros);
            }
        }
        
        // LOD Header (12 bytes) - 与 LODHeader.h 格式一致
        writer.writeU16(sec.dominantBlockId);
        writer.writeU16(sec.nonEmptyCount);
        writer.writeU16(sec.tickingCount);
        writer.writeU16(sec.fluidCount);
        writer.writeU8(sec.averageLight);
        writer.writeU8(sec.physicsMask);
        writer.writeU8(sec.roughness);
        writer.writeU8(sec.uniformLight);
    }
    
    return buffer;
}

std::vector<uint8_t> CrustRegionWriter::compress(const std::vector<uint8_t>& data) {
    // TODO: 实现 LZ4/ZSTD 压缩
    // 目前返回原始数据
    return data;
}

uint32_t CrustRegionWriter::calculateCRC32(const uint8_t* data, size_t size) {
    return compute_crc32(data, size);
}

// ============================================================================
// CrustRegionReader 实现
// ============================================================================

CrustRegionReader::CrustRegionReader(const std::string& path)
    : path_(path)
{
#ifdef _WIN32
    fopen_s(&file_, path.c_str(), "rb");
#else
    file_ = fopen(path.c_str(), "rb");
#endif
    
    if (!file_) {
        return;  // valid_ remains false
    }
    
    // 读取文件头
    if (fread(&header_, sizeof(FileHeader), 1, file_) != 1) {
        fclose(file_);
        file_ = nullptr;
        return;
    }
    
    // 验证魔数和版本
    if (!header_.isValid()) {
        fclose(file_);
        file_ = nullptr;
        return;
    }
    
    // 读取索引表偏移
    uint64_t indexOffset = 0;
    std::memcpy(&indexOffset, header_.reserved, sizeof(uint64_t));
    
    // 跳转到索引表位置
    if (fseek(file_, static_cast<long>(indexOffset), SEEK_SET) != 0) {
        fclose(file_);
        file_ = nullptr;
        return;
    }
    
    // 读取索引表
    entries_.resize(header_.chunk_count);
    if (header_.chunk_count > 0) {
        if (fread(entries_.data(), sizeof(ChunkEntry), header_.chunk_count, file_) 
            != header_.chunk_count) {
            fclose(file_);
            file_ = nullptr;
            return;
        }
    }
    
    // 构建坐标索引映射
    for (size_t i = 0; i < entries_.size(); i++) {
        uint64_t key = packCoord(entries_[i].chunk_x, entries_[i].chunk_z);
        chunkIndex_[key] = i;
    }
    
    valid_ = true;
}

CrustRegionReader::~CrustRegionReader() {
    if (file_) {
        fclose(file_);
        file_ = nullptr;
    }
}

bool CrustRegionReader::hasChunk(int32_t chunkX, int32_t chunkZ) const {
    uint64_t key = packCoord(chunkX, chunkZ);
    return chunkIndex_.find(key) != chunkIndex_.end();
}

std::unique_ptr<SerializedChunk> CrustRegionReader::readChunk(
    int32_t chunkX, int32_t chunkZ) 
{
    if (!valid_ || !file_) return nullptr;
    
    uint64_t key = packCoord(chunkX, chunkZ);
    auto it = chunkIndex_.find(key);
    if (it == chunkIndex_.end()) {
        return nullptr;
    }
    
    return readChunkData(entries_[it->second]);
}

void CrustRegionReader::forEachChunk(
    std::function<void(const SerializedChunk&)> callback) 
{
    if (!valid_ || !file_) return;
    
    for (const auto& entry : entries_) {
        auto chunk = readChunkData(entry);
        if (chunk) {
            callback(*chunk);
        }
    }
}

std::unique_ptr<SerializedChunk> CrustRegionReader::readChunkData(
    const ChunkEntry& entry) 
{
    // 跳转到数据位置
    if (fseek(file_, static_cast<long>(entry.file_offset), SEEK_SET) != 0) {
        return nullptr;
    }
    
    // 读取压缩数据
    std::vector<uint8_t> compressedData(entry.compressed_size);
    if (fread(compressedData.data(), 1, entry.compressed_size, file_) 
        != entry.compressed_size) {
        return nullptr;
    }
    
    // 验证 CRC32
    uint32_t crc = compute_crc32(compressedData.data(), compressedData.size());
    if (crc != entry.crc32) {
        return nullptr;  // 数据损坏
    }
    
    // 解压
    std::vector<uint8_t> rawData = decompress(compressedData, 
                                               header_.getCompression());
    
    // 反序列化
    return deserializeChunkData(rawData, entry.chunk_x, entry.chunk_z);
}

std::vector<uint8_t> CrustRegionReader::decompress(
    const std::vector<uint8_t>& data, 
    CompressionType type) 
{
    // TODO: 实现 LZ4/ZSTD 解压
    // 目前假设无压缩
    return data;
}

std::unique_ptr<SerializedChunk> CrustRegionReader::deserializeChunkData(
    const std::vector<uint8_t>& data,
    int32_t chunkX, int32_t chunkZ) 
{
    auto chunk = std::make_unique<SerializedChunk>();
    chunk->chunkX = chunkX;
    chunk->chunkZ = chunkZ;
    
    ByteReader reader(data.data(), data.size());
    
    try {
        // 1. ChunkDataHeader
        uint64_t sectionMask = reader.readU64();
        uint16_t heightmapSize = reader.readU16();
        uint8_t heightmapFlags = reader.readU8();
        reader.skip(5);  // reserved
        
        chunk->heightmapFlags = heightmapFlags;
        
        // 2. 高度图
        auto readHeightmap = [&]() -> std::vector<int16_t> {
            std::vector<int16_t> hm(256);
            for (int i = 0; i < 256; i++) {
                hm[i] = reader.readI16();
            }
            return hm;
        };
        
        if (heightmapFlags & REGION_HM_MOTION_BLOCKING) {
            chunk->motionBlocking = readHeightmap();
        }
        if (heightmapFlags & REGION_HM_MOTION_BLOCKING_NO_LEAVES) {
            chunk->motionBlockingNoLeaves = readHeightmap();
        }
        if (heightmapFlags & REGION_HM_OCEAN_FLOOR) {
            chunk->oceanFloor = readHeightmap();
        }
        if (heightmapFlags & REGION_HM_WORLD_SURFACE) {
            chunk->worldSurface = readHeightmap();
        }
        
        // 3. Sections
        for (int8_t y = header_.min_section_y; y <= header_.max_section_y; y++) {
            int index = y - header_.min_section_y;
            if (!((sectionMask >> index) & 1)) continue;
            
            SerializedChunk::SectionData sec;
            sec.sectionY = y;
            
            // Section Header
            sec.flags = reader.readU16();
            
            // Block Data
            if (sec.flags & SECTION_FLAG_HAS_BLOCKS) {
                sec.blockData = reader.readBytes(SERIALIZED_BLOCK_DATA_SIZE);
            }
            
            // Light Data
            if (sec.flags & SECTION_FLAG_HAS_LIGHT) {
                sec.lightData = reader.readBytes(SERIALIZED_LIGHT_DATA_SIZE);
            }
            
            // LOD Header (12 bytes) - 与 LODHeader.h 格式一致
            sec.dominantBlockId = reader.readU16();
            sec.nonEmptyCount = reader.readU16();
            sec.tickingCount = reader.readU16();
            sec.fluidCount = reader.readU16();
            sec.averageLight = reader.readU8();
            sec.physicsMask = reader.readU8();
            sec.roughness = reader.readU8();
            sec.uniformLight = reader.readU8();
            
            chunk->sections.push_back(std::move(sec));
        }
        
    } catch (const std::exception&) {
        return nullptr;
    }
    
    return chunk;
}

} // namespace io
} // namespace crust
