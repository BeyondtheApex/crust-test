/**
 * CrustRegionMmapIO.cpp - mmap 区域文件读写实现
 */

#include "io/CrustRegionMmapIO.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "memory/SectionDataPool.h"
#include "memory/SectionComplexData.h"
#include "memory/UnifiedComplexData.h"
#include "memory/UnifiedComplexDataStore.h"
#include "entity/EntityRegistry.h"
#include "entity/BlockEntityRegistry.h"

#include <cstring>
#include <algorithm>
#include <stdexcept>

namespace crust {
namespace io {

// ============================================================================
// CrustRegionMmapWriter 实现
// ============================================================================

CrustRegionMmapWriter::CrustRegionMmapWriter(const std::string& path, const Options& options)
    : path_(path)
    , options_(options)
{
}

CrustRegionMmapWriter::~CrustRegionMmapWriter() {
    if (file_) {
        fclose(file_);
    }
}

int CrustRegionMmapWriter::writeFromWorld(World* world, int minCx, int minCz, int maxCx, int maxCz) {
    if (!world) return -1;
    
    // 确保坐标有序
    if (minCx > maxCx) std::swap(minCx, maxCx);
    if (minCz > maxCz) std::swap(minCz, maxCz);
    
    minChunkX_ = minCx;
    minChunkZ_ = minCz;
    maxChunkX_ = maxCx;
    maxChunkZ_ = maxCz;
    
    // 预分配目录
    int width = maxCx - minCx + 1;
    int depth = maxCz - minCz + 1;
    chunkEntries_.resize(width * depth);
    
    // 遍历所有区块
    for (int cz = minCz; cz <= maxCz; cz++) {
        for (int cx = minCx; cx <= maxCx; cx++) {
            ChunkColumn* column = world->getColumn(cx, cz);
            if (!column) continue;
            
            writeChunk(column);
        }
    }
    
    finish();
    return static_cast<int>(chunkCount_);
}

bool CrustRegionMmapWriter::writeChunk(ChunkColumn* chunk) {
    if (!chunk) return false;
    
    // 获取 SectionDataPool、BlobStore、ComplexDataStore 和 Registries
    World* world = chunk->getWorld();
    if (!world) return false;
    auto& pool = world->getContext().getSectionDataPool();
    auto& blobStore = world->getContext().getBlobStore();
    auto& complexStore = world->getContext().getComplexDataStore();
    auto& blockEntityRegistry = world->getContext().getBlockEntityRegistry();
    
    int cx = chunk->getChunkX();
    int cz = chunk->getChunkZ();
    
    // 计算目录索引
    int idx = (cz - minChunkZ_) * (maxChunkX_ - minChunkX_ + 1) + (cx - minChunkX_);
    if (idx < 0 || idx >= static_cast<int>(chunkEntries_.size())) {
        return false;
    }
    
    ChunkDirEntry& entry = chunkEntries_[idx];
    entry.chunk_x = cx;
    entry.chunk_z = cz;
    entry.flags = 1;  // 标记为有效
    entry.first_section_idx = sectionCount_;
    
    uint64_t sectionMask = 0;
    int sectionsWritten = 0;
    
    // 遍历 Section
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; sy++) {
        Section* section = chunk->getSection(sy);
        if (!section) continue;
        
        int bitIndex = sy - options_.minSectionY;
        sectionMask |= (1ULL << bitIndex);
        
        writeSectionToPool(section, sy, pool, blobStore, complexStore, blockEntityRegistry);
        sectionsWritten++;
    }
    
    entry.setSectionMask(sectionMask);
    entry.section_count = sectionsWritten;
    sectionCount_ += sectionsWritten;
    chunkCount_++;
    
    return true;
}

void CrustRegionMmapWriter::writeSectionToPool(Section* section, int8_t sectionY, SectionDataPool& pool, BlobStore& blobStore, UnifiedComplexDataStore& complexStore, BlockEntityRegistry& blockEntityRegistry) {
    // 预留空间
    size_t offset = sectionPool_.size();
    sectionPool_.resize(offset + FILE_SECTION_SIZE);
    
    FileSectionData* fileSection = reinterpret_cast<FileSectionData*>(sectionPool_.data() + offset);
    std::memset(fileSection, 0, sizeof(FileSectionData));
    
    // 获取 SectionData
    SectionData* data = section->getSectionData(pool);
    
    if (data) {
        // 复制完整的 SectionData
        // Header (128 bytes)
        std::memcpy(fileSection->header, data, SECTION_HEADER_SIZE);
        
        // BlockData (8192 bytes)
        std::memcpy(fileSection->blocks, data->blocks, SECTION_BLOCK_DATA_SIZE);
        
        // LightData (4096 bytes)
        std::memcpy(fileSection->light, data->block_light, SECTION_BLOCK_LIGHT_SIZE);
        std::memcpy(fileSection->light + SECTION_BLOCK_LIGHT_SIZE, 
                    data->sky_light, SECTION_SKY_LIGHT_SIZE);
    }
    
    // LOD Header - 存储到扩展区域
    const LODHeader& lod = section->getLOD();
    std::memcpy(fileSection->lod_extended, &lod, sizeof(LODHeader));
    
    // 存储 sectionY 到扩展区域
    fileSection->lod_extended[sizeof(LODHeader)] = static_cast<uint8_t>(sectionY);
    
    // 写入复杂数据 (如果有) - 使用 UnifiedComplexData API
    if (options_.includeComplexData) {
        UnifiedComplexData* unified = section->getComplexData(complexStore);
        if (unified) {
            // 序列化 BlockEntity 数据
            SectionComplexData* blockEntityData = unified->getBlockEntityData();
            if (blockEntityData && blockEntityData->getCount() > 0) {
                size_t serializedSize = blockEntityData->getSerializedSize(blockEntityRegistry, blobStore);
                if (serializedSize > 0) {
                    ComplexDataIndex cidx;
                    cidx.chunk_x = 0;  // 将在 finish 中设置
                    cidx.chunk_z = 0;
                    cidx.section_y = sectionY;
                    cidx.type = static_cast<uint8_t>(ComplexDataType::BLOCK_ENTITY);
                    cidx.data_offset = complexPool_.size();
                    cidx.data_size = static_cast<uint32_t>(serializedSize);
                    
                    size_t oldSize = complexPool_.size();
                    complexPool_.resize(oldSize + serializedSize);
                    blockEntityData->serialize(complexPool_.data() + oldSize, serializedSize, blockEntityRegistry, blobStore);
                    
                    complexIndices_.push_back(cidx);
                }
            }
        }
    }
}

void CrustRegionMmapWriter::finish() {
    file_ = fopen(path_.c_str(), "wb");
    if (!file_) {
        throw std::runtime_error("Cannot create file: " + path_);
    }
    
    // 构建文件头
    RegionFileHeader header;
    header.chunk_count = chunkCount_;
    header.total_sections = sectionCount_;
    header.min_chunk_x = minChunkX_;
    header.min_chunk_z = minChunkZ_;
    header.max_chunk_x = maxChunkX_;
    header.max_chunk_z = maxChunkZ_;
    header.min_section_y = options_.minSectionY;
    header.max_section_y = options_.maxSectionY;
    header.sections_per_chunk = options_.maxSectionY - options_.minSectionY + 1;
    
    // 计算偏移
    size_t headerSize = sizeof(RegionFileHeader);
    size_t chunkDirSize = chunkEntries_.size() * sizeof(ChunkDirEntry);
    size_t sectionPoolSize = sectionPool_.size();
    size_t complexIndexSize = complexIndices_.size() * sizeof(ComplexDataIndex);
    size_t complexPoolSize = complexPool_.size();
    
    header.chunk_dir_offset = headerSize;
    header.section_pool_offset = headerSize + chunkDirSize;
    header.complex_index_offset = header.section_pool_offset + sectionPoolSize;
    header.complex_pool_offset = header.complex_index_offset + complexIndexSize;
    header.section_pool_size = sectionPoolSize;
    header.complex_pool_size = complexPoolSize;
    
    // 写入文件头
    fwrite(&header, sizeof(header), 1, file_);
    
    // 写入区块目录
    fwrite(chunkEntries_.data(), sizeof(ChunkDirEntry), chunkEntries_.size(), file_);
    
    // 写入 Section 池
    fwrite(sectionPool_.data(), 1, sectionPool_.size(), file_);
    
    // 写入复杂数据索引
    if (!complexIndices_.empty()) {
        fwrite(complexIndices_.data(), sizeof(ComplexDataIndex), complexIndices_.size(), file_);
    }
    
    // 写入复杂数据
    if (!complexPool_.empty()) {
        fwrite(complexPool_.data(), 1, complexPool_.size(), file_);
    }
    
    fclose(file_);
    file_ = nullptr;
}

// ============================================================================
// CrustRegionMmapReader 实现
// ============================================================================

CrustRegionMmapReader::CrustRegionMmapReader(const std::string& path)
    : path_(path)
{
#ifdef _WIN32
    // Windows mmap
    fileHandle_ = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fileHandle_ == INVALID_HANDLE_VALUE) {
        return;
    }
    
    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(fileHandle_, &fileSize)) {
        CloseHandle(fileHandle_);
        fileHandle_ = INVALID_HANDLE_VALUE;
        return;
    }
    mappedSize_ = static_cast<size_t>(fileSize.QuadPart);
    
    mappingHandle_ = CreateFileMappingA(fileHandle_, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mappingHandle_) {
        CloseHandle(fileHandle_);
        fileHandle_ = INVALID_HANDLE_VALUE;
        return;
    }
    
    mapped_ = MapViewOfFile(mappingHandle_, FILE_MAP_READ, 0, 0, 0);
    if (!mapped_) {
        CloseHandle(mappingHandle_);
        CloseHandle(fileHandle_);
        mappingHandle_ = nullptr;
        fileHandle_ = INVALID_HANDLE_VALUE;
        return;
    }
#else
    // POSIX mmap
    fd_ = open(path.c_str(), O_RDONLY);
    if (fd_ < 0) {
        return;
    }
    
    struct stat st;
    if (fstat(fd_, &st) < 0) {
        close(fd_);
        fd_ = -1;
        return;
    }
    mappedSize_ = st.st_size;
    
    mapped_ = mmap(nullptr, mappedSize_, PROT_READ, MAP_PRIVATE, fd_, 0);
    if (mapped_ == MAP_FAILED) {
        mapped_ = nullptr;
        close(fd_);
        fd_ = -1;
        return;
    }
#endif
    
    // 验证并设置指针
    if (mappedSize_ < sizeof(RegionFileHeader)) {
        return;
    }
    
    header_ = reinterpret_cast<const RegionFileHeader*>(mapped_);
    if (!header_->isValid()) {
        return;
    }
    
    const uint8_t* base = reinterpret_cast<const uint8_t*>(mapped_);
    chunkDir_ = reinterpret_cast<const ChunkDirEntry*>(base + header_->chunk_dir_offset);
    sectionPool_ = base + header_->section_pool_offset;
    
    if (header_->complex_index_offset > 0) {
        complexIndex_ = reinterpret_cast<const ComplexDataIndex*>(base + header_->complex_index_offset);
    }
    if (header_->complex_pool_offset > 0) {
        complexPool_ = base + header_->complex_pool_offset;
    }
}

CrustRegionMmapReader::~CrustRegionMmapReader() {
#ifdef _WIN32
    if (mapped_) {
        UnmapViewOfFile(mapped_);
    }
    if (mappingHandle_) {
        CloseHandle(mappingHandle_);
    }
    if (fileHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(fileHandle_);
    }
#else
    if (mapped_) {
        munmap(mapped_, mappedSize_);
    }
    if (fd_ >= 0) {
        close(fd_);
    }
#endif
}

int CrustRegionMmapReader::getChunkDirIndex(int32_t chunkX, int32_t chunkZ) const {
    if (!header_) return -1;
    
    if (chunkX < header_->min_chunk_x || chunkX > header_->max_chunk_x ||
        chunkZ < header_->min_chunk_z || chunkZ > header_->max_chunk_z) {
        return -1;
    }
    
    int width = header_->max_chunk_x - header_->min_chunk_x + 1;
    return (chunkZ - header_->min_chunk_z) * width + (chunkX - header_->min_chunk_x);
}

const ChunkDirEntry* CrustRegionMmapReader::getChunkEntry(int32_t chunkX, int32_t chunkZ) const {
    int idx = getChunkDirIndex(chunkX, chunkZ);
    if (idx < 0) return nullptr;
    
    const ChunkDirEntry* entry = &chunkDir_[idx];
    return entry->isValid() ? entry : nullptr;
}

const FileSectionData* CrustRegionMmapReader::getFileSectionData(int32_t chunkX, int32_t chunkZ, 
                                                                   int8_t sectionY) const {
    const ChunkDirEntry* entry = getChunkEntry(chunkX, chunkZ);
    if (!entry) return nullptr;
    
    // 检查 section 是否存在
    int bitIndex = sectionY - header_->min_section_y;
    if (bitIndex < 0 || bitIndex >= 64) return nullptr;
    
    uint64_t mask = entry->getSectionMask();
    if (!((mask >> bitIndex) & 1)) return nullptr;
    
    // 计算 section 在池中的索引
    // 统计此 section 之前有多少个 section
    uint64_t lowerMask = (1ULL << bitIndex) - 1;
    int sectionIndex = entry->first_section_idx;
    
#ifdef _MSC_VER
    sectionIndex += static_cast<int>(__popcnt64(mask & lowerMask));
#else
    sectionIndex += __builtin_popcountll(mask & lowerMask);
#endif
    
    // 获取 FileSectionData 指针
    return reinterpret_cast<const FileSectionData*>(
        sectionPool_ + sectionIndex * FILE_SECTION_SIZE);
}

bool CrustRegionMmapReader::loadSectionData(SectionData* dest, int32_t chunkX, int32_t chunkZ, 
                                             int8_t sectionY) const {
    const FileSectionData* fileSection = getFileSectionData(chunkX, chunkZ, sectionY);
    if (!fileSection || !dest) return false;
    
    // 安全复制: 处理 FileSectionData 和 SectionData 之间的布局差异
    // FileSectionData 布局:
    //   header[128] + blocks[8192] + light[4096] + lod_extended[128] = 12544
    // SectionData 布局:
    //   SectionHeader(128) + blocks[8192] + block_light[2048] + sky_light[2048] = 12416
    
    // 1. 复制 Header (注意: SectionHeader 有 std::atomic，需要特殊处理)
    const SectionHeader* srcHeader = reinterpret_cast<const SectionHeader*>(fileSection->header);
    
    // 复制非 atomic 部分
    dest->header.state = srcHeader->state;
    dest->header.reserved_01 = srcHeader->reserved_01;  // 保留字节
    dest->header.biome_palette_size = srcHeader->biome_palette_size;
    dest->header.reserved_04 = srcHeader->reserved_04;  // 保留字段
    dest->header.reserved_08 = srcHeader->reserved_08;  // 保留字节
    dest->header.reserved_09 = srcHeader->reserved_09;  // 保留字节
    dest->header.reserved_0a = srcHeader->reserved_0a;  // 保留字节
    dest->header.biome_flags = srcHeader->biome_flags;
    dest->header.timestamp = srcHeader->timestamp;
    dest->header.checksum = srcHeader->checksum;
    dest->header.dominant_biome_id = srcHeader->dominant_biome_id;
    dest->header.reserved = srcHeader->reserved;
    
    // atomic version 需要 store
    dest->header.version.store(srcHeader->version.load(std::memory_order_relaxed), 
                                std::memory_order_relaxed);
    
    // 复制 biome 数据
    std::memcpy(dest->header.biome_indices, srcHeader->biome_indices, BIOME_SAMPLE_COUNT);
    std::memcpy(dest->header.biome_palette, srcHeader->biome_palette, 
                BIOME_PALETTE_MAX_SIZE * sizeof(uint16_t));
    
    // 2. 复制方块数据
    std::memcpy(dest->blocks, fileSection->blocks, sizeof(dest->blocks));
    
    // 3. 复制光照数据 (文件中是连续的 4096 字节，需要拆分)
    std::memcpy(dest->block_light, fileSection->light, SECTION_BLOCK_LIGHT_SIZE);
    std::memcpy(dest->sky_light, fileSection->light + SECTION_BLOCK_LIGHT_SIZE, SECTION_SKY_LIGHT_SIZE);
    
    return true;
}

const LODHeader* CrustRegionMmapReader::getLODHeader(int32_t chunkX, int32_t chunkZ, 
                                                      int8_t sectionY) const {
    const ChunkDirEntry* entry = getChunkEntry(chunkX, chunkZ);
    if (!entry) return nullptr;
    
    int bitIndex = sectionY - header_->min_section_y;
    if (bitIndex < 0 || bitIndex >= 64) return nullptr;
    
    uint64_t mask = entry->getSectionMask();
    if (!((mask >> bitIndex) & 1)) return nullptr;
    
    uint64_t lowerMask = (1ULL << bitIndex) - 1;
    int sectionIndex = entry->first_section_idx;
    
#ifdef _MSC_VER
    sectionIndex += static_cast<int>(__popcnt64(mask & lowerMask));
#else
    sectionIndex += __builtin_popcountll(mask & lowerMask);
#endif
    
    const FileSectionData* fileSection = reinterpret_cast<const FileSectionData*>(
        sectionPool_ + sectionIndex * FILE_SECTION_SIZE);
    
    return reinterpret_cast<const LODHeader*>(fileSection->lod_extended);
}

const void* CrustRegionMmapReader::getComplexData(int32_t chunkX, int32_t chunkZ, 
                                                   int8_t sectionY,
                                                   ComplexDataType type, 
                                                   uint32_t* outSize) const {
    if (!complexIndex_ || !complexPool_) return nullptr;
    
    // 线性搜索复杂数据索引 (可优化为二分或哈希)
    // 这里假设复杂数据不多
    size_t indexCount = (header_->complex_pool_offset - header_->complex_index_offset) 
                        / sizeof(ComplexDataIndex);
    
    for (size_t i = 0; i < indexCount; i++) {
        const ComplexDataIndex& idx = complexIndex_[i];
        if (idx.chunk_x == static_cast<uint32_t>(chunkX) &&
            idx.chunk_z == static_cast<uint32_t>(chunkZ) &&
            idx.section_y == sectionY &&
            idx.type == static_cast<uint8_t>(type)) {
            
            if (outSize) *outSize = idx.data_size;
            return complexPool_ + idx.data_offset;
        }
    }
    
    return nullptr;
}

int CrustRegionMmapReader::loadToWorld(World* world, int offsetX, int offsetZ) {
    if (!world || !isValid()) return -1;
    
    // 获取 SectionDataPool
    auto& pool = world->getContext().getSectionDataPool();
    
    int loadedCount = 0;
    
    forEachSection([&](int32_t cx, int32_t cz, int8_t sy, const FileSectionData* fileData) {
        if (!fileData) return;
        
        int targetCx = cx + offsetX;
        int targetCz = cz + offsetZ;
        
        // 获取或创建 Section
        Section* section = world->getOrCreateSection(targetCx, sy, targetCz);
        if (!section) return;
        
        // 膨胀并复制数据
        section->inflate(pool);
        SectionData* targetData = section->getSectionData(pool);
        if (!targetData) return;
        
        // 使用安全的加载方法
        loadSectionData(targetData, cx, cz, sy);
        
        // 从文件中的 LOD 扩展区域读取 LODHeader
        const LODHeader* fileLod = reinterpret_cast<const LODHeader*>(fileData->lod_extended);
        LODHeader& targetLod = section->getLODMutable();
        targetLod = *fileLod;
        
        loadedCount++;
    });
    
    return loadedCount;
}

void CrustRegionMmapReader::forEachChunk(std::function<void(const ChunkDirEntry&)> callback) const {
    if (!isValid() || !callback) return;
    
    int width = header_->max_chunk_x - header_->min_chunk_x + 1;
    int depth = header_->max_chunk_z - header_->min_chunk_z + 1;
    
    for (int i = 0; i < width * depth; i++) {
        if (chunkDir_[i].isValid()) {
            callback(chunkDir_[i]);
        }
    }
}

void CrustRegionMmapReader::forEachSection(
    std::function<void(int32_t, int32_t, int8_t, const FileSectionData*)> callback) const {
    
    if (!isValid() || !callback) return;
    
    forEachChunk([&](const ChunkDirEntry& entry) {
        uint64_t mask = entry.getSectionMask();
        int sectionIdx = entry.first_section_idx;
        
        for (int8_t sy = header_->min_section_y; sy <= header_->max_section_y; sy++) {
            int bitIndex = sy - header_->min_section_y;
            if ((mask >> bitIndex) & 1) {
                const FileSectionData* fileSection = reinterpret_cast<const FileSectionData*>(
                    sectionPool_ + sectionIdx * FILE_SECTION_SIZE);
                
                callback(entry.chunk_x, entry.chunk_z, sy, fileSection);
                sectionIdx++;
            }
        }
    });
}

} // namespace io
} // namespace crust
