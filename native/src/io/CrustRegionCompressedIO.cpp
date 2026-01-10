/**
 * CrustRegionCompressedIO.cpp - 压缩区域文件读写实现
 */

#include "io/CrustRegionCompressedIO.h"
#include "memory/SectionData.h"
#include "memory/SectionDataPool.h"
#include "memory/SectionComplexData.h"
#include "memory/SectionStructureData.h"
#include "memory/SectionEntityData.h"
#include "memory/SectionTickData.h"
#include "memory/UnifiedComplexData.h"
#include "memory/UnifiedComplexDataStore.h"
#include "memory/ContainerStorage.h"
#include "entity/EntityRegistry.h"
#include "entity/BlockEntityRegistry.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include <cstdio>
#include <algorithm>
#include <unordered_map>
#include <mutex>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace crust {

namespace io {

// ============================================================================
// 各数据部分的压缩配置
// ============================================================================

// 区块基础数据 (方块、光照、高度图) - 使用 LZ4 快速压缩
static const CompressionConfig CHUNK_DATA_COMPRESSION = 
    CompressionConfig(CompressionType::LZ4, CompressionLevel::DEFAULT);

// BlockEntity 复杂数据 - 使用 LZ4 快速压缩
static const CompressionConfig BLOCK_ENTITY_COMPRESSION = 
    CompressionConfig(CompressionType::LZ4, CompressionLevel::DEFAULT);

// Structure 复杂数据 - 使用 LZ4 快速压缩
static const CompressionConfig STRUCTURE_COMPRESSION = 
    CompressionConfig(CompressionType::LZ4, CompressionLevel::DEFAULT);

// Entity 复杂数据 - 使用 LZ4 快速压缩
static const CompressionConfig ENTITY_COMPRESSION = 
    CompressionConfig(CompressionType::LZ4, CompressionLevel::DEFAULT);

// Tick 计划刻数据 - 使用 LZ4 快速压缩
static const CompressionConfig TICK_DATA_COMPRESSION = 
    CompressionConfig(CompressionType::LZ4, CompressionLevel::DEFAULT);

// Container 容器数据 - 使用 LZ4 快速压缩
static const CompressionConfig CONTAINER_COMPRESSION = 
    CompressionConfig(CompressionType::LZ4, CompressionLevel::DEFAULT);

// ============================================================================
// CrustRegionCompressedWriter 实现
// ============================================================================

CrustRegionCompressedWriter::CrustRegionCompressedWriter(const std::string& path, 
                                                          const Options& options)
    : path_(path), options_(options) {
    
    file_ = fopen(path.c_str(), "wb");
    if (!file_) {
        throw std::runtime_error("Failed to create file: " + path);
    }
    
    // 初始化头部
    header_.minSectionY = options.minSectionY;
    header_.maxSectionY = options.maxSectionY;
    header_.sectionsPerChunk = static_cast<uint8_t>(options.maxSectionY - options.minSectionY + 1);
    header_.defaultCompression = static_cast<uint8_t>(options.compression.type);
    
    // 预留头部空间
    fseek(file_, HEADER_SIZE, SEEK_SET);
}

CrustRegionCompressedWriter::~CrustRegionCompressedWriter() {
    if (file_) {
        finish();
    }
}

int CrustRegionCompressedWriter::writeFromWorld(World* world, 
                                                  int minCx, int minCz, 
                                                  int maxCx, int maxCz) {
    if (!world || !file_) return -1;
    
    int count = 0;
    
    for (int cz = minCz; cz <= maxCz; cz++) {
        for (int cx = minCx; cx <= maxCx; cx++) {
            ChunkColumn* chunk = world->getColumn(cx, cz);
            if (chunk && writeChunk(chunk)) {
                count++;
            }
        }
    }
    
    return count;
}

bool CrustRegionCompressedWriter::writeChunk(ChunkColumn* chunk) {
    if (!chunk || !file_) return false;
    
    int32_t chunkX = chunk->getChunkX();
    int32_t chunkZ = chunk->getChunkZ();
    
    // 1. 序列化区块
    std::vector<uint8_t> rawData = serializeChunk(chunk);
    if (rawData.empty()) return false;
    
    // 2. 收集复杂数据 (如果启用)
    if (options_.includeComplexData) {
        World* world = chunk->getWorld();
        if (world) {
            UnifiedComplexDataStore& complexStore = world->getComplexDataStore();
            ContainerPagePool& containerPool = world->getContainerPagePool();
            BlobStore& blobStore = world->getContext().getBlobStore();
            EntityRegistry& entityRegistry = world->getContext().getEntityRegistry();
            BlockEntityRegistry& blockEntityRegistry = world->getContext().getBlockEntityRegistry();
            for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; sy++) {
                Section* section = chunk->getSection(sy);
                if (section && section->isInflated()) {
                    serializeSectionComplexData(section, chunkX, chunkZ, sy, complexStore, containerPool, blobStore, entityRegistry, blockEntityRegistry);
                }
            }
        }
    }
    
    // 3. 压缩
    std::vector<uint8_t> compressedData = CompressorHelper::compress(rawData, options_.compression);
    if (compressedData.empty()) {
        // 压缩失败，使用原始数据
        compressedData = rawData;
    }
    
    // 4. 获取当前位置
    uint64_t currentOffset = static_cast<uint64_t>(ftell(file_));
    
    // 5. 写入压缩数据
    size_t written = fwrite(compressedData.data(), 1, compressedData.size(), file_);
    if (written != compressedData.size()) return false;
    
    // 6. 记录索引
    ChunkIndexEntry entry;
    entry.chunkX = chunkX;
    entry.chunkZ = chunkZ;
    entry.fileOffset = currentOffset;
    entry.compressedSize = static_cast<uint32_t>(compressedData.size());
    entry.uncompressedSize = static_cast<uint32_t>(rawData.size());
    entry.compressionType = static_cast<uint8_t>(
        compressedData.size() < rawData.size() ? options_.compression.type : CompressionType::NONE
    );
    entry.flags = 1;  // 有效
    
    // 计算 Section 掩码
    uint32_t sectionMask = 0;
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; sy++) {
        if (chunk->hasSection(sy)) {
            int bitIndex = sy - options_.minSectionY;
            sectionMask |= (1u << bitIndex);
        }
    }
    entry.setSectionMask(sectionMask);
    
    entries_.push_back(entry);
    dataSize_ += compressedData.size();
    
    return true;
}

std::vector<uint8_t> CrustRegionCompressedWriter::serializeChunk(ChunkColumn* chunk) {
    std::vector<uint8_t> buffer;
    buffer.reserve(64 * 1024);  // 预分配 64KB
    
    // 获取 SectionDataPool
    World* world = chunk->getWorld();
    if (!world) {
        return buffer;  // 返回空 buffer
    }
    auto& pool = world->getContext().getSectionDataPool();
    
    // 写入区块头部 (16 bytes)
    // [0-3]   chunkX
    // [4-7]   chunkZ
    // [8]     sectionCount
    // [9]     heightmapFlags (标识哪些高度图被存储)
    // [10-15] 保留
    int32_t cx = chunk->getChunkX();
    int32_t cz = chunk->getChunkZ();
    buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&cx), 
                  reinterpret_cast<uint8_t*>(&cx) + 4);
    buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&cz), 
                  reinterpret_cast<uint8_t*>(&cz) + 4);
    
    // Section 数量
    uint8_t sectionCount = 0;
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; sy++) {
        if (chunk->hasSection(sy)) sectionCount++;
    }
    buffer.push_back(sectionCount);
    
    // 高度图标志 - 固定存储所有4种高度图
    // bit 0: WORLD_SURFACE
    // bit 1: MOTION_BLOCKING  
    // bit 2: OCEAN_FLOOR
    // bit 3: MOTION_BLOCKING_NO_LEAVES
    uint8_t heightmapFlags = 0x0F;  // 所有4种高度图都存储
    buffer.push_back(heightmapFlags);
    
    buffer.push_back(0);  // 保留
    buffer.push_back(0);
    buffer.push_back(0);
    buffer.push_back(0);
    
    // 填充到 16 字节
    buffer.resize(16, 0);
    
    // 写入高度图数据 - 固定内存布局，一次性拷贝 (2048 bytes)
    const int16_t* heightmapData = chunk->getHeightmapDataPtr();
    buffer.insert(buffer.end(), 
                  reinterpret_cast<const uint8_t*>(heightmapData),
                  reinterpret_cast<const uint8_t*>(heightmapData) + ChunkColumn::HEIGHTMAP_DATA_SIZE);
    
    // 写入每个 Section
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; sy++) {
        Section* section = chunk->getSection(sy);
        if (section && section->isInflated()) {
            serializeSection(buffer, section, sy, pool);
        }
    }
    
    return buffer;
}

void CrustRegionCompressedWriter::serializeSection(std::vector<uint8_t>& buffer, 
                                                    Section* section, 
                                                    int8_t sectionY,
                                                    SectionDataPool& pool) {
    SectionData* data = section->getSectionData(pool);
    if (!data) return;
    
    // Section 头部 (8 bytes)
    buffer.push_back(static_cast<uint8_t>(sectionY));  // sectionY
    buffer.push_back(data->header.reserved_01);         // 保留字节
    buffer.push_back(data->header.state);               // state
    buffer.push_back(0);                                // reserved
    
    uint32_t dataFlags = 0;
    if (true) dataFlags |= 0x01;  // has blocks
    if (true) dataFlags |= 0x02;  // has light
    
    buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&dataFlags),
                  reinterpret_cast<uint8_t*>(&dataFlags) + 4);
    
    // 方块数据 (8192 bytes)
    buffer.insert(buffer.end(), 
                  reinterpret_cast<uint8_t*>(data->blocks),
                  reinterpret_cast<uint8_t*>(data->blocks) + SECTION_BLOCK_DATA_SIZE);
    
    // 光照数据 (4096 bytes)
    buffer.insert(buffer.end(), data->block_light, 
                  data->block_light + SECTION_BLOCK_LIGHT_SIZE);
    buffer.insert(buffer.end(), data->sky_light, 
                  data->sky_light + SECTION_SKY_LIGHT_SIZE);
    
    // LOD Header (128 bytes)
    const LODHeader& lod = section->getLOD();
    buffer.insert(buffer.end(), 
                  reinterpret_cast<const uint8_t*>(&lod),
                  reinterpret_cast<const uint8_t*>(&lod) + sizeof(LODHeader));
}

void CrustRegionCompressedWriter::serializeSectionComplexData(Section* section, 
                                                               int32_t chunkX, int32_t chunkZ, 
                                                               int8_t sectionY, 
                                                               UnifiedComplexDataStore& complexStore,
                                                               ContainerPagePool& containerPool,
                                                               BlobStore& blobStore,
                                                               EntityRegistry& entityRegistry,
                                                               BlockEntityRegistry& blockEntityRegistry) {
    // 使用新的 UnifiedComplexData API
    UnifiedComplexData* unified = section->getComplexData(complexStore);
    if (!unified) return;  // 没有任何复杂数据
    
    // 辅助 lambda: 压缩并写入复杂数据块
    auto writeCompressedBlock = [this, chunkX, chunkZ, sectionY](
        const uint8_t* rawData, size_t rawSize, uint16_t entryCount,
        SectionDataType dataType, const CompressionConfig& compression) {
        
        if (rawSize == 0) return;
        
        uint32_t offset = static_cast<uint32_t>(complexPool_.size());
        
        // 尝试压缩
        std::vector<uint8_t> compressed = CompressorHelper::compress(
            std::vector<uint8_t>(rawData, rawData + rawSize), compression);
        
        bool useCompression = !compressed.empty() && compressed.size() < rawSize;
        const uint8_t* dataToWrite = useCompression ? compressed.data() : rawData;
        size_t dataSize = useCompression ? compressed.size() : rawSize;
        
        ComplexDataBlockHeader blockHeader;
        blockHeader.dataSize = static_cast<uint32_t>(dataSize);
        blockHeader.entryCount = entryCount;
        blockHeader.compressionType = useCompression ? 
            static_cast<uint8_t>(compression.type) : 0;
        blockHeader.flags = useCompression ? 1 : 0;  // bit 0: compressed
        // 原始大小存储在扩展区域 (如果压缩了)
        
        size_t oldSize = complexPool_.size();
        // 如果压缩了，需要额外存储原始大小 (4 bytes)
        size_t extraHeaderSize = useCompression ? sizeof(uint32_t) : 0;
        complexPool_.resize(oldSize + sizeof(ComplexDataBlockHeader) + extraHeaderSize + dataSize);
        
        std::memcpy(complexPool_.data() + oldSize, &blockHeader, sizeof(blockHeader));
        size_t writePos = oldSize + sizeof(ComplexDataBlockHeader);
        
        if (useCompression) {
            uint32_t originalSize = static_cast<uint32_t>(rawSize);
            std::memcpy(complexPool_.data() + writePos, &originalSize, sizeof(originalSize));
            writePos += sizeof(originalSize);
        }
        
        std::memcpy(complexPool_.data() + writePos, dataToWrite, dataSize);
        
        complexIndices_.emplace_back(chunkX, chunkZ, sectionY, dataType, offset);
        complexFlags_ |= static_cast<uint32_t>(dataType);
    };
    
    // 1. 序列化 BlockEntity 数据
    SectionComplexData* blockEntityData = unified->getBlockEntityData();
    if (blockEntityData && blockEntityData->getCount() > 0) {
        size_t serializedSize = blockEntityData->getSerializedSize(blockEntityRegistry, blobStore);
        if (serializedSize > 0) {
            std::vector<uint8_t> tempBuffer(serializedSize);
            blockEntityData->serialize(tempBuffer.data(), serializedSize, blockEntityRegistry, blobStore);
            writeCompressedBlock(tempBuffer.data(), serializedSize,
                                 blockEntityData->getCount(),
                                 SectionDataType::BLOCK_ENTITY,
                                 BLOCK_ENTITY_COMPRESSION);
        }
    }
    
    // 2. 序列化 Structure 数据
    SectionStructureData* structData = unified->getStructureData();
    if (structData && !structData->isEmpty()) {
        size_t serializedSize = structData->getSerializedSize();
        if (serializedSize > 0) {
            std::vector<uint8_t> tempBuffer(serializedSize);
            structData->serialize(tempBuffer.data(), serializedSize);
            uint16_t entryCount = static_cast<uint16_t>(
                structData->getStructureStartCount() + structData->getStructureRefCount());
            writeCompressedBlock(tempBuffer.data(), serializedSize,
                                 entryCount,
                                 SectionDataType::STRUCTURE,
                                 STRUCTURE_COMPRESSION);
        }
    }
    
    // 3. 序列化 Entity 数据
    SectionEntityData* entityData = unified->getEntityData();
    if (entityData && !entityData->isEmpty()) {
        size_t serializedSize = entityData->getSerializedSize(entityRegistry, blobStore);
        if (serializedSize > 0) {
            std::vector<uint8_t> tempBuffer(serializedSize);
            entityData->serialize(tempBuffer.data(), serializedSize, entityRegistry, blobStore);
            writeCompressedBlock(tempBuffer.data(), serializedSize,
                                 entityData->getCount(),
                                 SectionDataType::ENTITY,
                                 ENTITY_COMPRESSION);
        }
    }
    
    // 4. 序列化 Tick 数据 (块和流体 Tick 一起序列化)
    SectionTickData* tickData = unified->getTickData();
    if (tickData && !tickData->isEmpty()) {
        size_t serializedSize = tickData->getSerializedSize();
        if (serializedSize > 0) {
            std::vector<uint8_t> tempBuffer(serializedSize);
            tickData->serialize(tempBuffer.data(), serializedSize);
            writeCompressedBlock(tempBuffer.data(), serializedSize,
                                 tickData->getTotalCount(),
                                 SectionDataType::BLOCK_TICKS,
                                 TICK_DATA_COMPRESSION);
            // 同时标记 FLUID_TICKS
            complexFlags_ |= static_cast<uint32_t>(SectionDataType::FLUID_TICKS);
        }
    }
    
    // 5. 序列化 Container 数据 (收集所有容器页)
    std::vector<uint32_t> containerPageIds;
    
    // 从 BlockEntity 收集容器页 ID
    SectionComplexData* beDataForContainer = unified->getBlockEntityData();
    if (beDataForContainer) {
        beDataForContainer->forEach(blockEntityRegistry, [&containerPageIds](uint32_t handle, const BlockEntityCore* core) {
            if (core && core->hasContainer()) {
                containerPageIds.push_back(core->container_page_id);
            }
            return true;  // 继续遍历
        });
    }
    
    // 从 Entity 收集容器页 ID
    SectionEntityData* entityDataForContainer = unified->getEntityData();
    if (entityDataForContainer) {
        entityDataForContainer->forEach(entityRegistry, [&containerPageIds](uint32_t handle, const EntityCore* core) {
            if (core && core->hasContainer()) {
                containerPageIds.push_back(core->container_page_id);
            }
            return true;  // 继续遍历
        });
    }
    
    // 序列化容器数据
    if (!containerPageIds.empty()) {
        std::vector<uint8_t> containerBuffer;
        size_t serializedSize = ContainerSerializer::serialize(containerPageIds, containerBuffer, containerPool, blobStore);
        if (serializedSize > 0) {
            writeCompressedBlock(containerBuffer.data(), serializedSize,
                                 static_cast<uint16_t>(containerPageIds.size()),
                                 SectionDataType::CONTAINER,
                                 CONTAINER_COMPRESSION);
        }
    }
}

void CrustRegionCompressedWriter::finish() {
    if (!file_) return;
    
    // 1. 记录区块索引表位置
    uint64_t indexPos = static_cast<uint64_t>(ftell(file_));
    
    // 2. 写入区块索引表
    if (!entries_.empty()) {
        fwrite(entries_.data(), sizeof(ChunkIndexEntry), entries_.size(), file_);
    }
    
    // 3. 写入复杂数据索引表 (如果有)
    uint64_t complexIndexPos = 0;
    if (!complexIndices_.empty()) {
        complexIndexPos = static_cast<uint64_t>(ftell(file_));
        fwrite(complexIndices_.data(), sizeof(SectionComplexIndex), complexIndices_.size(), file_);
    }
    
    // 4. 写入复杂数据池 (如果有)
    uint64_t complexPoolPos = 0;
    if (!complexPool_.empty()) {
        complexPoolPos = static_cast<uint64_t>(ftell(file_));
        fwrite(complexPool_.data(), 1, complexPool_.size(), file_);
    }
    
    // 5. 更新头部
    header_.chunkCount = static_cast<uint32_t>(entries_.size());
    header_.indexOffset = indexPos;
    header_.indexCount = static_cast<uint32_t>(entries_.size());
    header_.dataSize = dataSize_;
    
    // 复杂数据相关
    header_.complexIndexOffset = complexIndexPos;
    header_.complexIndexCount = static_cast<uint32_t>(complexIndices_.size());
    header_.complexPoolOffset = complexPoolPos;
    header_.complexPoolSize = complexPool_.size();
    header_.complexFlags = complexFlags_;
    
    // 6. 写入头部
    fseek(file_, 0, SEEK_SET);
    fwrite(&header_, sizeof(header_), 1, file_);
    
    fclose(file_);
    file_ = nullptr;
}

// ============================================================================
// CrustRegionCompressedReader 实现
// ============================================================================

CrustRegionCompressedReader::CrustRegionCompressedReader(const std::string& path)
    : path_(path) {
    
#ifdef _WIN32
    // Windows: 使用 CreateFile + CreateFileMapping + MapViewOfFile
    fileHandle_ = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fileHandle_ == INVALID_HANDLE_VALUE) return;
    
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
    // POSIX: 使用 mmap
    fd_ = open(path.c_str(), O_RDONLY);
    if (fd_ < 0) return;
    
    struct stat st;
    if (fstat(fd_, &st) < 0) {
        close(fd_);
        fd_ = -1;
        return;
    }
    mappedSize_ = static_cast<size_t>(st.st_size);
    
    mapped_ = mmap(nullptr, mappedSize_, PROT_READ, MAP_PRIVATE, fd_, 0);
    if (mapped_ == MAP_FAILED) {
        mapped_ = nullptr;
        close(fd_);
        fd_ = -1;
        return;
    }
#endif
    
    // 验证文件头
    if (mappedSize_ < sizeof(RegionHeaderV3)) {
        // 文件太小
        return;
    }
    
    header_ = reinterpret_cast<const RegionHeaderV3*>(mapped_);
    if (!header_->isValid()) {
        header_ = nullptr;
        return;
    }
    
    // 设置指针
    dataPtr_ = reinterpret_cast<const uint8_t*>(mapped_) + HEADER_SIZE;
    
    if (header_->indexOffset > 0 && header_->indexCount > 0) {
        indexTable_ = reinterpret_cast<const ChunkIndexEntry*>(
            reinterpret_cast<const uint8_t*>(mapped_) + header_->indexOffset);
        
        // 建立索引缓存
        for (uint32_t i = 0; i < header_->indexCount; i++) {
            indexCache_[coordKey(indexTable_[i].chunkX, indexTable_[i].chunkZ)] = static_cast<int>(i);
        }
    }
    
    // ===== 初始化复杂数据访问指针 =====
    if (header_->hasComplexData()) {
        // 设置复杂数据索引表指针
        if (header_->complexIndexOffset > 0 && header_->complexIndexCount > 0) {
            complexIndexTable_ = reinterpret_cast<const SectionComplexIndex*>(
                reinterpret_cast<const uint8_t*>(mapped_) + header_->complexIndexOffset);
            
            // 建立复杂数据索引缓存
            for (uint32_t i = 0; i < header_->complexIndexCount; i++) {
                const SectionComplexIndex& idx = complexIndexTable_[i];
                uint64_t key = complexKey(idx.chunkX, idx.chunkZ, idx.sectionY, idx.dataType);
                complexIndexCache_[key] = i;
            }
        }
        
        // 设置复杂数据池指针
        if (header_->complexPoolOffset > 0 && header_->complexPoolSize > 0) {
            complexPoolPtr_ = reinterpret_cast<const uint8_t*>(mapped_) + header_->complexPoolOffset;
        }
    }
}

CrustRegionCompressedReader::~CrustRegionCompressedReader() {
#ifdef _WIN32
    if (mapped_) UnmapViewOfFile(mapped_);
    if (mappingHandle_) CloseHandle(mappingHandle_);
    if (fileHandle_ != INVALID_HANDLE_VALUE) CloseHandle(fileHandle_);
#else
    if (mapped_) munmap(mapped_, mappedSize_);
    if (fd_ >= 0) close(fd_);
#endif
}

const ChunkIndexEntry* CrustRegionCompressedReader::getChunkEntry(int32_t chunkX, int32_t chunkZ) const {
    if (!isValid() || !indexTable_) return nullptr;
    
    auto it = indexCache_.find(coordKey(chunkX, chunkZ));
    if (it != indexCache_.end()) {
        return &indexTable_[it->second];
    }
    return nullptr;
}

std::vector<uint8_t> CrustRegionCompressedReader::decompressChunk(int32_t chunkX, int32_t chunkZ) const {
    const ChunkIndexEntry* entry = getChunkEntry(chunkX, chunkZ);
    if (!entry || !entry->isValid()) return {};
    
    // 定位压缩数据
    const uint8_t* srcPtr = reinterpret_cast<const uint8_t*>(mapped_) + entry->fileOffset;
    
    // 解压
    return CompressorHelper::decompressToVector(
        srcPtr, entry->compressedSize,
        entry->uncompressedSize,
        static_cast<CompressionType>(entry->compressionType)
    );
}

bool CrustRegionCompressedReader::loadChunkToWorld(World* world, int32_t chunkX, int32_t chunkZ,
                                                    int offsetX, int offsetZ) const {
    std::vector<uint8_t> data = decompressChunk(chunkX, chunkZ);
    if (data.empty()) return false;
    
    return deserializeChunk(world, data, chunkX + offsetX, chunkZ + offsetZ);
}

int CrustRegionCompressedReader::loadToWorld(World* world, int offsetX, int offsetZ) const {
    if (!world || !isValid()) return -1;
    
    int count = 0;
    forEachChunk([&](const ChunkIndexEntry& entry) {
        if (loadChunkToWorld(world, entry.chunkX, entry.chunkZ, offsetX, offsetZ)) {
            count++;
        }
    });
    
    return count;
}

void CrustRegionCompressedReader::forEachChunk(std::function<void(const ChunkIndexEntry&)> callback) const {
    if (!isValid() || !indexTable_ || !callback) return;
    
    for (uint32_t i = 0; i < header_->indexCount; i++) {
        if (indexTable_[i].isValid()) {
            callback(indexTable_[i]);
        }
    }
}

CrustRegionCompressedReader::Stats CrustRegionCompressedReader::getStats() const {
    Stats stats = {0, 0, 0, 0.0};
    
    if (!isValid() || !indexTable_) return stats;
    
    for (uint32_t i = 0; i < header_->indexCount; i++) {
        if (indexTable_[i].isValid()) {
            stats.chunkCount++;
            stats.compressedSize += indexTable_[i].compressedSize;
            stats.uncompressedSize += indexTable_[i].uncompressedSize;
        }
    }
    
    if (stats.uncompressedSize > 0) {
        stats.compressionRatio = 1.0 - (static_cast<double>(stats.compressedSize) / 
                                         static_cast<double>(stats.uncompressedSize));
    }
    
    return stats;
}

bool CrustRegionCompressedReader::deserializeChunk(World* world, const std::vector<uint8_t>& data,
                                                    int32_t targetCx, int32_t targetCz) const {
    if (data.size() < 16) return false;
    
    // 获取 SectionDataPool
    auto& pool = world->getContext().getSectionDataPool();
    
    const uint8_t* ptr = data.data();
    const uint8_t* dataEnd = data.data() + data.size();
    
    // 读取区块头部 (使用 memcpy 避免未对齐访问)
    // [0-3]   chunkX
    // [4-7]   chunkZ
    // [8]     sectionCount
    // [9]     heightmapFlags
    // [10-15] 保留
    int32_t cx, cz;
    std::memcpy(&cx, ptr, sizeof(int32_t));
    std::memcpy(&cz, ptr + 4, sizeof(int32_t));
    uint8_t sectionCount = ptr[8];
    uint8_t heightmapFlags = ptr[9];
    ptr += 16;
    
    (void)cx; (void)cz;  // 使用 targetCx/targetCz 替代
    
    // 确保区块列存在
    ChunkColumn* column = world->getOrCreateColumn(targetCx, targetCz);
    if (!column) return false;
    
    // 读取高度图数据 - 固定内存布局
    // 如果所有4种高度图都存储 (heightmapFlags == 0x0F)，可以一次性拷贝
    if (heightmapFlags == 0x0F) {
        // 一次性拷贝整个高度图数据 (2048 bytes)
        if (ptr + ChunkColumn::HEIGHTMAP_DATA_SIZE > dataEnd) return false;
        std::memcpy(column->getHeightmapDataPtr(), ptr, ChunkColumn::HEIGHTMAP_DATA_SIZE);
        ptr += ChunkColumn::HEIGHTMAP_DATA_SIZE;
    } else {
        // 逐个读取存在的高度图类型
        for (int type = 0; type < static_cast<int>(HeightmapType::COUNT); type++) {
            if (heightmapFlags & (1 << type)) {
                if (ptr + 256 * sizeof(int16_t) > dataEnd) break;
                int16_t* heightmap = column->getHeightmapArray(static_cast<HeightmapType>(type));
                std::memcpy(heightmap, ptr, 256 * sizeof(int16_t));
                ptr += 256 * sizeof(int16_t);
            }
        }
    }
    
    // 读取每个 Section
    for (uint8_t i = 0; i < sectionCount; i++) {
        if (ptr + 8 >= dataEnd) break;
        
        // Section 头部 (使用 memcpy 避免未对齐访问)
        int8_t sectionY = static_cast<int8_t>(ptr[0]);
        // uint8_t flags = ptr[1];
        // uint8_t state = ptr[2];
        uint32_t dataFlags;
        std::memcpy(&dataFlags, ptr + 4, sizeof(uint32_t));
        ptr += 8;
        
        // 获取或创建 Section
        Section* section = world->getOrCreateSection(targetCx, sectionY, targetCz);
        if (!section) continue;
        
        section->inflate(pool);
        SectionData* sectionData = section->getSectionData(pool);
        if (!sectionData) continue;
        
        // 读取方块数据
        if (dataFlags & 0x01) {
            if (ptr + SECTION_BLOCK_DATA_SIZE > dataEnd) break;
            std::memcpy(sectionData->blocks, ptr, SECTION_BLOCK_DATA_SIZE);
            ptr += SECTION_BLOCK_DATA_SIZE;
        }
        
        // 读取光照数据
        if (dataFlags & 0x02) {
            if (ptr + SECTION_BLOCK_LIGHT_SIZE + SECTION_SKY_LIGHT_SIZE > dataEnd) break;
            std::memcpy(sectionData->block_light, ptr, SECTION_BLOCK_LIGHT_SIZE);
            ptr += SECTION_BLOCK_LIGHT_SIZE;
            std::memcpy(sectionData->sky_light, ptr, SECTION_SKY_LIGHT_SIZE);
            ptr += SECTION_SKY_LIGHT_SIZE;
        }
        
        // 读取 LOD Header
        if (ptr + sizeof(LODHeader) <= dataEnd) {
            LODHeader& lod = section->getLODMutable();
            std::memcpy(&lod, ptr, sizeof(LODHeader));
            ptr += sizeof(LODHeader);
        }
        
        // 加载该 Section 的复杂数据 (如果有)
        if (hasComplexData()) {
            deserializeComplexDataToSection(world, section, targetCx, targetCz, sectionY);
        }
    }
    
    return true;
}

std::vector<uint8_t> CrustRegionCompressedReader::decompressComplexBlock(
    const SectionComplexIndex& index) const {
    
    if (!complexPoolPtr_ || !header_) return {};
    
    // 定位到复杂数据块
    const uint8_t* blockPtr = complexPoolPtr_ + index.dataOffset;
    
    // 读取块头部
    ComplexDataBlockHeader blockHeader;
    std::memcpy(&blockHeader, blockPtr, sizeof(blockHeader));
    blockPtr += sizeof(ComplexDataBlockHeader);
    
    // 检查是否压缩
    bool isCompressed = (blockHeader.flags & 1) != 0;
    
    if (!isCompressed) {
        // 无压缩，直接返回数据
        return std::vector<uint8_t>(blockPtr, blockPtr + blockHeader.dataSize);
    }
    
    // 读取原始大小
    uint32_t originalSize;
    std::memcpy(&originalSize, blockPtr, sizeof(originalSize));
    blockPtr += sizeof(originalSize);
    
    // 解压数据
    uint32_t compressedSize = blockHeader.dataSize - sizeof(originalSize);
    return CompressorHelper::decompressToVector(
        blockPtr, compressedSize, originalSize,
        static_cast<CompressionType>(blockHeader.compressionType));
}

bool CrustRegionCompressedReader::deserializeComplexDataToSection(
    World* world, Section* section, int32_t chunkX, int32_t chunkZ, int8_t sectionY) const {
    
    if (!world || !section || !complexIndexTable_ || !complexPoolPtr_) return false;
    
    // 获取所需的存储引用
    UnifiedComplexDataStore& complexStore = world->getComplexDataStore();
    ContainerPagePool& containerPool = world->getContainerPagePool();
    BlobStore& blobStore = world->getContext().getBlobStore();
    EntityRegistry& entityRegistry = world->getContext().getEntityRegistry();
    BlockEntityRegistry& blockEntityRegistry = world->getContext().getBlockEntityRegistry();
    
    bool anyLoaded = false;
    
    // 获取或创建 UnifiedComplexData
    UnifiedComplexData* unified = section->getOrCreateComplexData(complexStore);
    if (!unified) return false;
    
    // 容器 ID 映射 (反序列化容器时更新)
    std::unordered_map<uint32_t, uint32_t> containerIdMapping;
    
    // 尝试加载各类型复杂数据
    static const SectionDataType dataTypes[] = {
        SectionDataType::CONTAINER,     // 先加载容器，建立 ID 映射
        SectionDataType::BLOCK_ENTITY,
        SectionDataType::STRUCTURE,
        SectionDataType::ENTITY,
        SectionDataType::BLOCK_TICKS
    };
    
    for (SectionDataType dataType : dataTypes) {
        uint64_t key = complexKey(chunkX, chunkZ, sectionY, static_cast<uint8_t>(dataType));
        auto it = complexIndexCache_.find(key);
        if (it == complexIndexCache_.end()) continue;
        
        const SectionComplexIndex& index = complexIndexTable_[it->second];
        
        // 解压数据块
        std::vector<uint8_t> decompressed = decompressComplexBlock(index);
        if (decompressed.empty()) continue;
        
        // 根据类型反序列化
        switch (dataType) {
            case SectionDataType::CONTAINER: {
                // 反序列化容器数据，建立 ID 映射
                ContainerSerializer::deserialize(
                    decompressed.data(), decompressed.size(), containerIdMapping,
                    containerPool, blobStore);
                anyLoaded = true;
                break;
            }
            case SectionDataType::BLOCK_ENTITY: {
                SectionComplexData* blockEntityData = unified->getOrCreateBlockEntityData();
                if (blockEntityData) {
                    blockEntityData->deserialize(decompressed.data(), decompressed.size(), blockEntityRegistry, blobStore);
                    // 重映射容器 ID
                    if (!containerIdMapping.empty()) {
                        blockEntityData->remapContainerIds(containerIdMapping, blockEntityRegistry);
                    }
                    anyLoaded = true;
                }
                break;
            }
            case SectionDataType::STRUCTURE: {
                SectionStructureData* structData = unified->getOrCreateStructureData();
                if (structData) {
                    structData->deserialize(decompressed.data(), decompressed.size());
                    anyLoaded = true;
                }
                break;
            }
            case SectionDataType::ENTITY: {
                SectionEntityData* entityData = unified->getOrCreateEntityData();
                if (entityData) {
                    entityData->deserialize(decompressed.data(), decompressed.size(), entityRegistry, blobStore);
                    // 重映射容器 ID
                    if (!containerIdMapping.empty()) {
                        entityData->remapContainerIds(containerIdMapping, entityRegistry);
                    }
                    anyLoaded = true;
                }
                break;
            }
            case SectionDataType::BLOCK_TICKS: {
                // BLOCK_TICKS 包含 block 和 fluid ticks
                SectionTickData* tickData = unified->getOrCreateTickData();
                if (tickData) {
                    tickData->deserialize(decompressed.data(), decompressed.size());
                    anyLoaded = true;
                }
                break;
            }
            default:
                break;
        }
    }
    
    return anyLoaded;
}

int CrustRegionCompressedReader::loadComplexDataToChunk(
    World* world, int32_t chunkX, int32_t chunkZ) const {
    
    if (!world || !hasComplexData()) return 0;
    
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return 0;
    
    int loadedCount = 0;
    
    // 遍历所有 Section，加载复杂数据
    for (int8_t sy = header_->minSectionY; sy <= header_->maxSectionY; sy++) {
        Section* section = column->getSection(sy);
        if (section && section->isInflated()) {
            if (deserializeComplexDataToSection(world, section, chunkX, chunkZ, sy)) {
                loadedCount++;
            }
        }
    }
    
    return loadedCount;
}

} // namespace io
} // namespace crust
