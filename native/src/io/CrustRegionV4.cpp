/**
 * CrustRegionV4.cpp - V4 格式实现
 *
 * V4 格式使用 LMDB 作为后端存储，支持单 chunk 随机读写
 */

#include "io/CrustRegionV4.h"
#include "io/CrustLMDB.h"
#include "io/CompressorHelper.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "memory/SectionComplexData.h"
#include "memory/SectionEntityData.h"
#include "memory/UnifiedComplexData.h"
#include "memory/LODHeader.h"
#include "memory/SectionPool.h"
#include "sync/DirtyTracker.h"
#include "world/ChunkColumn.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "entity/EntityRegistry.h"
#include "entity/BlockEntityRegistry.h"
#include <cstring>
#include <cassert>
#include <algorithm>
#include <stdexcept>

namespace crust {
namespace io {

// ============================================================================
// thread_local 缓冲区 (避免重复分配)
// ============================================================================

static thread_local std::vector<uint8_t> tl_serializeBuffer;
static thread_local std::vector<uint8_t> tl_compressBuffer;
static thread_local std::vector<uint8_t> tl_decompressBuffer;

// ============================================================================
// CrustRegionV4Writer 实现
// ============================================================================

CrustRegionV4Writer::CrustRegionV4Writer(CrustDatabase* db, const V4WriterOptions& options)
    : db_(db)
    , options_(options) {
}

bool CrustRegionV4Writer::writeChunk(ChunkColumn* chunk) {
    if (!chunk || !db_ || !db_->isOpen()) {
        return false;
    }
    
    // 获取 SectionDataPool
    World* world = chunk->getWorld();
    if (!world) {
        return false;
    }
    auto& pool = world->getContext().getSectionDataPool();
    auto& complexStore = world->getContext().getComplexDataStore();
    auto& blobStore = world->getContext().getBlobStore();
    auto& entityRegistry = world->getContext().getEntityRegistry();
    auto& blockEntityRegistry = world->getContext().getBlockEntityRegistry();
    
    // V4.1: 使用 Section 级存储，每个 Section 独立存储
    int32_t cx = chunk->getChunkX();
    int32_t cz = chunk->getChunkZ();
    
    // 写入各个 Section
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; ++sy) {
        Section* section = chunk->getSection(sy);
        if (!section || !section->isInflated()) {
            continue;
        }
        
        // 写入 Section 压缩数据
        if (!writeSectionAt(section, cx, sy, cz, pool, complexStore, blobStore,
                            entityRegistry, blockEntityRegistry)) {
            return false;
        }
        
        // 写入 SectionHeader (无压缩，快速 mmap 访问)
        if (!writeSectionHeader(section, cx, sy, cz)) {
            return false;
        }
    }
    
    // 写入 Chunk 元数据（高度图 + sectionMask）
    if (!writeChunkMeta(chunk)) {
        return false;
    }
    
    return true;
}

int CrustRegionV4Writer::writeFromWorld(World* world, 
                                         int32_t minCx, int32_t minCz,
                                         int32_t maxCx, int32_t maxCz) {
    if (!world || !db_ || !db_->isOpen()) {
        return 0;
    }
    
    int written = 0;
    
    // 开始批量事务
    if (!db_->beginTxn(TxnType::ReadWrite)) {
        return 0;
    }
    
    for (int32_t cz = minCz; cz <= maxCz; ++cz) {
        for (int32_t cx = minCx; cx <= maxCx; ++cx) {
            ChunkColumn* chunk = world->getColumn(cx, cz);
            if (chunk) {
                if (writeChunk(chunk)) {
                    ++written;
                }
            }
        }
    }
    
    // 提交事务
    if (!db_->commitTxn()) {
        return 0;
    }
    
    return written;
}

// ============================================================================
// Section 级别序列化
// ============================================================================

bool CrustRegionV4Writer::serializeSection(std::vector<uint8_t>& buffer, Section* section, SectionDataPool& pool,
                                            UnifiedComplexDataStore& complexStore, BlobStore& blobStore,
                                            EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry) {
    if (!section || !section->isInflated()) {
        return false;
    }
    
    SectionData* data = section->getSectionData(pool);
    if (!data) return false;
    
    // ========================================================================
    // Section 元数据 (8 bytes)
    // [0] state        - SectionState
    // [1] biome_flags  - Biome 标志位
    // [2-3] reserved
    // [4-7] dataFlags  - 复杂数据存在标志
    // ========================================================================
    buffer.push_back(data->header.state);
    buffer.push_back(data->header.biome_flags);
    buffer.push_back(0);  // reserved
    buffer.push_back(0);  // reserved
    
    // 检查是否有复杂数据
    // dataFlags: 0x01=blocks, 0x02=light, 0x04=BlockEntities, 0x08=Entities,
    //            0x10=StructureData, 0x20=TickData
    uint32_t dataFlags = 0x03;  // has blocks + has light
    UnifiedComplexData* unified = section->getComplexData(complexStore);
    
    bool hasBlockEntities = unified && unified->getBlockEntityData() && 
                            unified->getBlockEntityData()->getCount() > 0;
    bool hasEntities = unified && unified->getEntityData() && 
                       !unified->getEntityData()->isEmpty();
    bool hasStructure = unified && unified->getStructureData() && 
                        unified->getStructureData()->getSerializedSize() > 0;
    bool hasTicks = unified && unified->getTickData() && 
                    unified->getTickData()->getTotalCount() > 0;
    
    if (hasBlockEntities) dataFlags |= 0x04;
    if (hasEntities) dataFlags |= 0x08;
    if (hasStructure) dataFlags |= 0x10;
    if (hasTicks) dataFlags |= 0x20;
    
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
    
    // LOD Header (12 bytes)
    const LODHeader& lod = section->getLOD();
    buffer.insert(buffer.end(), 
                  reinterpret_cast<const uint8_t*>(&lod),
                  reinterpret_cast<const uint8_t*>(&lod) + sizeof(LODHeader));
    
    // Biome 数据
    uint16_t biomePaletteSize = section->getBiomePaletteSize();
    buffer.push_back(biomePaletteSize & 0xFF);
    buffer.push_back((biomePaletteSize >> 8) & 0xFF);
    
    if (biomePaletteSize <= 1) {
        uint16_t dominantBiome = section->getDominantBiome();
        buffer.push_back(dominantBiome & 0xFF);
        buffer.push_back((dominantBiome >> 8) & 0xFF);
    } else {
        buffer.insert(buffer.end(),
                      data->header.biome_indices,
                      data->header.biome_indices + BIOME_SAMPLE_COUNT);
        buffer.insert(buffer.end(),
                      reinterpret_cast<const uint8_t*>(data->header.biome_palette),
                      reinterpret_cast<const uint8_t*>(data->header.biome_palette) + SECTION_BIOME_PALETTE_SIZE);
    }
    
    // ========================================================================
    // 复杂数据序列化
    // 每种数据: [size:4] + [data:size]
    // ========================================================================
    
    // BlockEntities (0x04)
    if (hasBlockEntities) {
        SectionComplexData* blockEntityData = unified->getBlockEntityData();
        size_t serializedSize = blockEntityData->getSerializedSize(blockEntityRegistry, blobStore);
        uint32_t size32 = static_cast<uint32_t>(serializedSize);
        buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&size32),
                      reinterpret_cast<uint8_t*>(&size32) + 4);
        size_t offset = buffer.size();
        buffer.resize(offset + serializedSize);
        blockEntityData->serialize(buffer.data() + offset, serializedSize, blockEntityRegistry, blobStore);
    }
    
    // Entities (0x08)
    if (hasEntities) {
        SectionEntityData* entityData = unified->getEntityData();
        size_t serializedSize = entityData->getSerializedSize(entityRegistry, blobStore);
        uint32_t size32 = static_cast<uint32_t>(serializedSize);
        buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&size32),
                      reinterpret_cast<uint8_t*>(&size32) + 4);
        size_t offset = buffer.size();
        buffer.resize(offset + serializedSize);
        entityData->serialize(buffer.data() + offset, serializedSize, entityRegistry, blobStore);
    }
    
    // StructureData (0x10)
    if (hasStructure) {
        SectionStructureData* structureData = unified->getStructureData();
        size_t serializedSize = structureData->getSerializedSize();
        uint32_t size32 = static_cast<uint32_t>(serializedSize);
        buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&size32),
                      reinterpret_cast<uint8_t*>(&size32) + 4);
        size_t offset = buffer.size();
        buffer.resize(offset + serializedSize);
        structureData->serialize(buffer.data() + offset, serializedSize);
    }
    
    // TickData (0x20)
    if (hasTicks) {
        SectionTickData* tickData = unified->getTickData();
        size_t serializedSize = tickData->getSerializedSize();
        uint32_t size32 = static_cast<uint32_t>(serializedSize);
        buffer.insert(buffer.end(), reinterpret_cast<uint8_t*>(&size32),
                      reinterpret_cast<uint8_t*>(&size32) + 4);
        size_t offset = buffer.size();
        buffer.resize(offset + serializedSize);
        tickData->serialize(buffer.data() + offset, serializedSize);
    }
    
    return true;
}

bool CrustRegionV4Writer::writeSectionAt(Section* section, int32_t cx, int8_t sy, int32_t cz, 
                                          SectionDataPool& pool, UnifiedComplexDataStore& complexStore,
                                          BlobStore& blobStore, EntityRegistry& entityRegistry,
                                          BlockEntityRegistry& blockEntityRegistry) {
    if (!section || !db_ || !db_->isOpen()) {
        return false;
    }
    
    // 序列化 Section 数据
    tl_serializeBuffer.clear();
    tl_serializeBuffer.reserve(16 * 1024);  // ~13KB typical
    
    if (!serializeSection(tl_serializeBuffer, section, pool, complexStore, blobStore,
                          entityRegistry, blockEntityRegistry)) {
        return false;
    }
    
    // 计算压缩边界
    size_t compressBound = CompressorHelper::getCompressBound(
        tl_serializeBuffer.size(), options_.compression.type);
    
    size_t totalCapacity = sizeof(SectionDataV4Header) + compressBound;
    if (tl_compressBuffer.size() < totalCapacity) {
        tl_compressBuffer.resize(totalCapacity);
    }
    
    // 压缩 (跳过 header)
    uint8_t* compressDst = tl_compressBuffer.data() + sizeof(SectionDataV4Header);
    size_t compressedSize = CompressorHelper::compressToBuffer(
        tl_serializeBuffer.data(), tl_serializeBuffer.size(),
        compressDst, compressBound,
        options_.compression);
    
    if (compressedSize == 0 && !tl_serializeBuffer.empty()) {
        return false;
    }
    
    // 填充 header
    SectionDataV4Header* header = reinterpret_cast<SectionDataV4Header*>(tl_compressBuffer.data());
    *header = SectionDataV4Header();  // 初始化
    header->compressionType = static_cast<uint8_t>(options_.compression.type);
    header->flags = 0x03;  // has blocks + has light
    header->sectionY = sy;
    header->uncompressedSize = static_cast<uint16_t>(tl_serializeBuffer.size());
    header->compressedSize = static_cast<uint16_t>(compressedSize);
    header->nonEmptyCount = section->getLOD().nonEmptyCount;
    header->dominantBiome = section->getDominantBiome();
    
    // 写入 LMDB
    size_t exactSize = sizeof(SectionDataV4Header) + compressedSize;
    return db_->putSection(cx, sy, cz, tl_compressBuffer.data(), exactSize);
}

int CrustRegionV4Writer::writeDirtySections(ChunkColumn* chunk, World* world) {
    if (!chunk || !db_ || !db_->isOpen()) {
        return 0;
    }
    
    // 获取 SectionDataPool (优先使用参数 world，否则从 chunk 获取)
    World* effectiveWorld = world ? world : chunk->getWorld();
    if (!effectiveWorld) {
        return 0;
    }
    auto& pool = effectiveWorld->getContext().getSectionDataPool();
    auto& complexStore = effectiveWorld->getContext().getComplexDataStore();
    auto& blobStore = effectiveWorld->getContext().getBlobStore();
    auto& entityRegistry = effectiveWorld->getContext().getEntityRegistry();
    auto& blockEntityRegistry = effectiveWorld->getContext().getBlockEntityRegistry();
    
    int32_t cx = chunk->getChunkX();
    int32_t cz = chunk->getChunkZ();
    
    int written = 0;
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; ++sy) {
        Section* section = chunk->getSection(sy);
        if (!section) continue;
        
        // 检查是否有 unsaved 标志
        if (section->isUnsaved()) {
            if (writeSectionAt(section, cx, sy, cz, pool, complexStore, blobStore,
                               entityRegistry, blockEntityRegistry)) {
                // 保存成功后清除脏标记 (Section 的 FLAG_UNSAVED)
                section->clearFlag(Section::FLAG_UNSAVED);
                // 同时清除 per-world DirtyTracker 中的标记
                effectiveWorld->getContext().getDirtyTracker().markClean(
                    DirtyType::UNSAVED, cx, sy, cz
                );
                ++written;
            }
        }
    }
    
    return written;
}

bool CrustRegionV4Writer::serializeChunkMeta(std::vector<uint8_t>& buffer, ChunkColumn* chunk) {
    // ChunkMeta 只存储 Chunk 级别的数据
    // 复杂数据 (BlockEntities, Entities, TickData, StructureData) 已存储在各 Section 中
    
    // 高度图 (2048 bytes)
    const int16_t* heightmapData = chunk->getHeightmapDataPtr();
    buffer.insert(buffer.end(), 
                  reinterpret_cast<const uint8_t*>(heightmapData),
                  reinterpret_cast<const uint8_t*>(heightmapData) + ChunkColumn::HEIGHTMAP_DATA_SIZE);
    
    // TODO: 未来可以添加 Chunk 级别的其他数据，如:
    // - pendingBlockTicks (跨 Section 的 tick)
    // - 生物群系边界信息
    // - Chunk 状态标志
    
    return true;
}

bool CrustRegionV4Writer::writeChunkMeta(ChunkColumn* chunk) {
    if (!chunk || !db_ || !db_->isOpen()) {
        return false;
    }
    
    // 序列化元数据
    tl_serializeBuffer.clear();
    tl_serializeBuffer.reserve(8 * 1024);
    
    if (!serializeChunkMeta(tl_serializeBuffer, chunk)) {
        return false;
    }
    
    // 压缩
    size_t compressBound = CompressorHelper::getCompressBound(
        tl_serializeBuffer.size(), options_.compression.type);
    
    size_t totalCapacity = sizeof(ChunkMetaV4Header) + compressBound;
    if (tl_compressBuffer.size() < totalCapacity) {
        tl_compressBuffer.resize(totalCapacity);
    }
    
    uint8_t* compressDst = tl_compressBuffer.data() + sizeof(ChunkMetaV4Header);
    size_t compressedSize = CompressorHelper::compressToBuffer(
        tl_serializeBuffer.data(), tl_serializeBuffer.size(),
        compressDst, compressBound,
        options_.compression);
    
    if (compressedSize == 0 && !tl_serializeBuffer.empty()) {
        return false;
    }
    
    // 计算 sectionMask
    uint32_t sectionMask = 0;
    for (int8_t sy = options_.minSectionY; sy <= options_.maxSectionY; ++sy) {
        if (chunk->hasSection(sy)) {
            int bitIndex = sy - options_.minSectionY;
            sectionMask |= (1u << bitIndex);
        }
    }
    
    // 填充 header
    ChunkMetaV4Header* header = reinterpret_cast<ChunkMetaV4Header*>(tl_compressBuffer.data());
    *header = ChunkMetaV4Header();
    header->compressionType = static_cast<uint8_t>(options_.compression.type);
    header->flags = 0;
    header->chunkX = chunk->getChunkX();
    header->chunkZ = chunk->getChunkZ();
    header->heightmapFlags = 0x0F;
    header->complexDataFlags = options_.includeComplexData ? 0x01 : 0;
    header->uncompressedSize = static_cast<uint32_t>(tl_serializeBuffer.size());
    header->compressedSize = static_cast<uint32_t>(compressedSize);
    header->sectionMask = sectionMask;
    
    // 写入 LMDB
    size_t exactSize = sizeof(ChunkMetaV4Header) + compressedSize;
    return db_->putChunkMeta(chunk->getChunkX(), chunk->getChunkZ(),
                             tl_compressBuffer.data(), exactSize);
}

// ============================================================================
// SectionHeader 存储 (无压缩，快速 mmap 访问)
// ============================================================================

bool CrustRegionV4Writer::serializeSectionHeader(std::vector<uint8_t>& buffer, Section* section) {
    if (!section) return false;
    
    // SectionHeader 固定 50 字节:
    // - LODHeader (12 bytes)
    // - state (1 byte)
    // - flags (1 byte)  
    // - biome_palette_size (2 bytes)
    // - dominant_biome_id (2 bytes)
    // - reserved2 (32 bytes)
    constexpr size_t SECTION_HEADER_SIZE = 50;
    buffer.resize(SECTION_HEADER_SIZE);
    
    size_t offset = 0;
    
    // 1. LODHeader (12 bytes)
    const LODHeader& lod = section->getLOD();
    memcpy(buffer.data() + offset, &lod, sizeof(LODHeader));
    offset += sizeof(LODHeader);  // 12
    
    // 2. state (1 byte)
    uint8_t state = static_cast<uint8_t>(section->getState());
    buffer[offset++] = state;
    
    // 3. flags (1 byte)
    uint8_t flags = section->getFlags();
    buffer[offset++] = flags;
    
    // 4. biome_palette_size (2 bytes)
    uint16_t biomePaletteSize = section->getBiomePaletteSize();
    memcpy(buffer.data() + offset, &biomePaletteSize, 2);
    offset += 2;
    
    // 5. dominant_biome_id (2 bytes)
    uint16_t dominantBiome = section->getDominantBiome();
    memcpy(buffer.data() + offset, &dominantBiome, 2);
    offset += 2;
    
    // 6. reserved2 (32 bytes) - 预留给未来 LOD 扩展
    memset(buffer.data() + offset, 0, 32);
    offset += 32;
    
    // 验证大小
    assert(offset == SECTION_HEADER_SIZE);
    return true;
}

bool CrustRegionV4Writer::writeSectionHeader(Section* section, int32_t cx, int8_t sy, int32_t cz) {
    if (!section || !db_ || !db_->isOpen()) return false;
    
    // 序列化 SectionHeader
    thread_local std::vector<uint8_t> headerBuffer;
    if (!serializeSectionHeader(headerBuffer, section)) {
        return false;
    }
    
    // 写入 LMDB (无压缩)
    return db_->putSectionHeader(cx, static_cast<int32_t>(sy), cz,
                                  headerBuffer.data(), headerBuffer.size());
}

// ============================================================================
// CrustRegionV4Reader 实现
// ============================================================================

CrustRegionV4Reader::CrustRegionV4Reader(CrustDatabase* db, const V4ReaderOptions& options)
    : db_(db)
    , options_(options) {
}

bool CrustRegionV4Reader::chunkExists(int32_t cx, int32_t cz) {
    return db_ && db_->isOpen() && db_->chunkMetaExists(cx, cz);
}

bool CrustRegionV4Reader::loadChunkToWorld(World* world, int32_t cx, int32_t cz) {
    if (!world || !db_ || !db_->isOpen()) return false;
    
    // 获取 SectionDataPool 和其他所需 store
    auto& pool = world->getContext().getSectionDataPool();
    auto& complexStore = world->getContext().getComplexDataStore();
    auto& blobStore = world->getContext().getBlobStore();
    auto& entityRegistry = world->getContext().getEntityRegistry();
    auto& blockEntityRegistry = world->getContext().getBlockEntityRegistry();
    
    // 读取 ChunkMeta 获取 sectionMask
    const uint8_t* metaData = nullptr;
    size_t metaSize = 0;
    
    if (!db_->getChunkMetaPtr(cx, cz, &metaData, &metaSize)) {
        return false;
    }
    
    if (!metaData || metaSize < sizeof(ChunkMetaV4Header)) {
        return false;
    }
    
    const ChunkMetaV4Header* metaHeader = 
        reinterpret_cast<const ChunkMetaV4Header*>(metaData);
    
    if (!metaHeader->isValid()) {
        return false;
    }
    
    // 获取或创建 chunk
    ChunkColumn* chunk = world->getOrCreateColumn(cx, cz);
    if (!chunk) return false;
    
    // 加载 ChunkMeta (高度图等)
    if (!loadChunkMeta(cx, cz, chunk)) {
        return false;
    }
    
    // 根据 sectionMask 加载各个 Section
    int8_t minSectionY = options_.minSectionY;
    int8_t maxSectionY = options_.maxSectionY;
    
    for (int8_t sy = minSectionY; sy <= maxSectionY; ++sy) {
        int bitIndex = sy - minSectionY;
        if (!(metaHeader->sectionMask & (1u << bitIndex))) {
            continue;  // 此 Section 不存在
        }
        
        // 获取或创建 Section
        Section* section = chunk->getSection(sy);
        if (!section) {
            auto [newSection, handle] = Section::createWithHandle(world->getContext().getSectionPool());
            chunk->setSectionByHandle(sy, newSection, handle);
            
            section = newSection;
        }
        if (!section) continue;
        
        if (!loadSection(cx, sy, cz, section, pool, complexStore, blobStore,
                         entityRegistry, blockEntityRegistry)) {
            // Section 加载失败，继续尝试其他
            continue;
        }
    }
    
    return true;
}

// ============================================================================
// Section 级别读取
// ============================================================================

bool CrustRegionV4Reader::getSectionDataPtr(int32_t sx, int32_t sy, int32_t sz,
                                             const uint8_t** outData, size_t* outSize) {
    if (!db_ || !db_->isOpen()) {
        return false;
    }
    return db_->getSectionPtr(sx, sy, sz, outData, outSize);
}

bool CrustRegionV4Reader::sectionExists(int32_t sx, int32_t sy, int32_t sz) {
    if (!db_ || !db_->isOpen()) {
        return false;
    }
    return db_->sectionExists(sx, sy, sz);
}

bool CrustRegionV4Reader::getChunkMetaPtr(int32_t cx, int32_t cz,
                                           const uint8_t** outData, size_t* outSize) {
    if (!db_ || !db_->isOpen()) {
        return false;
    }
    return db_->getChunkMetaPtr(cx, cz, outData, outSize);
}

bool CrustRegionV4Reader::parseSectionData(const uint8_t* compressedData, size_t compressedSize,
                                            Section* section, SectionDataPool& pool,
                                            UnifiedComplexDataStore& complexStore, BlobStore& blobStore,
                                            EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry) {
    if (compressedSize < sizeof(SectionDataV4Header)) {
        return false;
    }
    
    const SectionDataV4Header* header = 
        reinterpret_cast<const SectionDataV4Header*>(compressedData);
    
    if (!header->isValid()) {
        return false;
    }
    
    // 解压数据
    const uint8_t* compressed = compressedData + sizeof(SectionDataV4Header);
    size_t actualCompressedSize = compressedSize - sizeof(SectionDataV4Header);
    
    if (tl_decompressBuffer.size() < header->uncompressedSize) {
        tl_decompressBuffer.resize(header->uncompressedSize);
    }
    
    CompressionType compressionType = static_cast<CompressionType>(header->compressionType);
    bool decompressOk = CompressorHelper::decompress(
        compressed, actualCompressedSize,
        tl_decompressBuffer.data(), header->uncompressedSize,
        compressionType);
    
    if (!decompressOk) {
        return false;
    }
    
    // 解析数据到 Section
    section->inflate(pool);
    SectionData* sectionData = section->getSectionData(pool);
    if (!sectionData) return false;
    
    const uint8_t* data = tl_decompressBuffer.data();
    size_t size = header->uncompressedSize;
    size_t pos = 0;
    
    // ========================================================================
    // Section 元数据 (8 bytes)
    // [0] state        - SectionState
    // [1] biome_flags  - Biome 标志位
    // [2-3] reserved
    // [4-7] dataFlags  - 复杂数据存在标志
    // ========================================================================
    if (pos + 8 > size) return false;
    sectionData->header.state = data[pos];
    sectionData->header.biome_flags = data[pos + 1];
    pos += 4;
    
    uint32_t dataFlags;
    std::memcpy(&dataFlags, data + pos, 4);
    pos += 4;
    
    // 方块数据 (8192 bytes)
    if (pos + SECTION_BLOCK_DATA_SIZE > size) return false;
    std::memcpy(sectionData->blocks, data + pos, SECTION_BLOCK_DATA_SIZE);
    pos += SECTION_BLOCK_DATA_SIZE;
    
    // 光照数据 (4096 bytes)
    if (pos + SECTION_BLOCK_LIGHT_SIZE + SECTION_SKY_LIGHT_SIZE > size) return false;
    std::memcpy(sectionData->block_light, data + pos, SECTION_BLOCK_LIGHT_SIZE);
    pos += SECTION_BLOCK_LIGHT_SIZE;
    std::memcpy(sectionData->sky_light, data + pos, SECTION_SKY_LIGHT_SIZE);
    pos += SECTION_SKY_LIGHT_SIZE;
    
    // LOD Header (12 bytes)
    if (pos + sizeof(LODHeader) > size) return false;
    std::memcpy(&section->getLODMutable(), data + pos, sizeof(LODHeader));
    pos += sizeof(LODHeader);
    
    // Biome 数据
    if (pos + 2 > size) return false;
    uint16_t biomePaletteSize = data[pos] | (data[pos + 1] << 8);
    pos += 2;
    
    if (biomePaletteSize <= 1) {
        if (pos + 2 > size) return false;
        uint16_t dominantBiome = data[pos] | (data[pos + 1] << 8);
        section->setDominantBiome(dominantBiome);
        pos += 2;
    } else {
        if (pos + BIOME_SAMPLE_COUNT + SECTION_BIOME_PALETTE_SIZE > size) return false;
        std::memcpy(sectionData->header.biome_indices, data + pos, BIOME_SAMPLE_COUNT);
        pos += BIOME_SAMPLE_COUNT;
        std::memcpy(sectionData->header.biome_palette, data + pos, SECTION_BIOME_PALETTE_SIZE);
        pos += SECTION_BIOME_PALETTE_SIZE;
    }
    
    // ========================================================================
    // 复杂数据反序列化
    // dataFlags: 0x04=BlockEntities, 0x08=Entities, 0x10=StructureData, 0x20=TickData
    // ========================================================================
    
    // BlockEntities (0x04)
    if (dataFlags & 0x04) {
        if (pos + 4 > size) return false;
        uint32_t blockEntitySize;
        std::memcpy(&blockEntitySize, data + pos, 4);
        pos += 4;
        
        if (pos + blockEntitySize > size) return false;
        
        UnifiedComplexData* unified = section->getOrCreateComplexData(complexStore);
        if (unified) {
            SectionComplexData* blockEntityData = unified->getOrCreateBlockEntityData();
            if (blockEntityData) {
                blockEntityData->deserialize(data + pos, blockEntitySize, blockEntityRegistry, blobStore);
            }
        }
        pos += blockEntitySize;
    }
    
    // Entities (0x08)
    if (dataFlags & 0x08) {
        if (pos + 4 > size) return false;
        uint32_t entitySize;
        std::memcpy(&entitySize, data + pos, 4);
        pos += 4;
        
        if (pos + entitySize > size) return false;
        
        UnifiedComplexData* unified = section->getOrCreateComplexData(complexStore);
        if (unified) {
            SectionEntityData* entityData = unified->getOrCreateEntityData();
            if (entityData) {
                entityData->deserialize(data + pos, entitySize, entityRegistry, blobStore);
            }
        }
        pos += entitySize;
    }
    
    // StructureData (0x10)
    if (dataFlags & 0x10) {
        if (pos + 4 > size) return false;
        uint32_t structureSize;
        std::memcpy(&structureSize, data + pos, 4);
        pos += 4;
        
        if (pos + structureSize > size) return false;
        
        UnifiedComplexData* unified = section->getOrCreateComplexData(complexStore);
        if (unified) {
            SectionStructureData* structureData = unified->getOrCreateStructureData();
            if (structureData) {
                structureData->deserialize(data + pos, structureSize);
            }
        }
        pos += structureSize;
    }
    
    // TickData (0x20)
    if (dataFlags & 0x20) {
        if (pos + 4 > size) return false;
        uint32_t tickSize;
        std::memcpy(&tickSize, data + pos, 4);
        pos += 4;
        
        if (pos + tickSize > size) return false;
        
        UnifiedComplexData* unified = section->getOrCreateComplexData(complexStore);
        if (unified) {
            SectionTickData* tickData = unified->getOrCreateTickData();
            if (tickData) {
                tickData->deserialize(data + pos, tickSize);
            }
        }
        pos += tickSize;
    }
    
    return true;
}

bool CrustRegionV4Reader::loadSection(int32_t sx, int32_t sy, int32_t sz, Section* section, 
                                       SectionDataPool& pool, UnifiedComplexDataStore& complexStore,
                                       BlobStore& blobStore, EntityRegistry& entityRegistry,
                                       BlockEntityRegistry& blockEntityRegistry) {
    if (!section || !db_ || !db_->isOpen()) {
        return false;
    }
    
    const uint8_t* data = nullptr;
    size_t size = 0;
    
    if (!db_->getSectionPtr(sx, sy, sz, &data, &size)) {
        return false;
    }
    
    return parseSectionData(data, size, section, pool, complexStore, blobStore,
                            entityRegistry, blockEntityRegistry);
}

bool CrustRegionV4Reader::parseChunkMetaData(const uint8_t* compressedData, size_t compressedSize,
                                              ChunkColumn* chunk) {
    if (compressedSize < sizeof(ChunkMetaV4Header)) {
        return false;
    }
    
    const ChunkMetaV4Header* header = 
        reinterpret_cast<const ChunkMetaV4Header*>(compressedData);
    
    if (!header->isValid()) {
        return false;
    }
    
    // 解压数据
    const uint8_t* compressed = compressedData + sizeof(ChunkMetaV4Header);
    size_t actualCompressedSize = compressedSize - sizeof(ChunkMetaV4Header);
    
    if (tl_decompressBuffer.size() < header->uncompressedSize) {
        tl_decompressBuffer.resize(header->uncompressedSize);
    }
    
    CompressionType compressionType = static_cast<CompressionType>(header->compressionType);
    bool decompressOk = CompressorHelper::decompress(
        compressed, actualCompressedSize,
        tl_decompressBuffer.data(), header->uncompressedSize,
        compressionType);
    
    if (!decompressOk) {
        return false;
    }
    
    const uint8_t* data = tl_decompressBuffer.data();
    size_t size = header->uncompressedSize;
    size_t offset = 0;
    
    // 解析高度图 (2048 bytes)
    if (offset + ChunkColumn::HEIGHTMAP_DATA_SIZE <= size) {
        int16_t* heightmapData = chunk->getHeightmapDataPtr();
        std::memcpy(heightmapData, data + offset, ChunkColumn::HEIGHTMAP_DATA_SIZE);
        offset += ChunkColumn::HEIGHTMAP_DATA_SIZE;
    }
    
    // 注意: 在新架构中，复杂数据(BlockEntities/Entities)存储在各个 Section 中
    // ChunkMeta 只包含 heightmaps 和 sectionMask
    
    return true;
}

bool CrustRegionV4Reader::loadChunkMeta(int32_t cx, int32_t cz, ChunkColumn* chunk) {
    if (!chunk || !db_ || !db_->isOpen()) {
        return false;
    }
    
    const uint8_t* data = nullptr;
    size_t size = 0;
    
    if (!db_->getChunkMetaPtr(cx, cz, &data, &size)) {
        return false;
    }
    
    return parseChunkMetaData(data, size, chunk);
}

// ============================================================================
// SectionHeader 读取 (无压缩，快速 mmap 访问)
// ============================================================================

bool CrustRegionV4Reader::parseSectionHeader(const uint8_t* data, size_t size, Section* section) {
    constexpr size_t SECTION_HEADER_SIZE = 50;
    
    if (!data || !section || size < SECTION_HEADER_SIZE) {
        return false;
    }
    
    size_t offset = 0;
    
    // 1. LODHeader (12 bytes)
    LODHeader& lod = section->getLODMutable();
    memcpy(&lod, data + offset, sizeof(LODHeader));
    offset += sizeof(LODHeader);  // 12
    
    // 2. state (1 byte)
    SectionState state = static_cast<SectionState>(data[offset++]);
    section->setState(state);
    
    // 3. flags (1 byte)
    uint8_t flags = data[offset++];
    section->setFlags(flags);
    
    // 4. biome_palette_size (2 bytes)
    uint16_t biomePaletteSize;
    memcpy(&biomePaletteSize, data + offset, 2);
    section->setBiomePaletteSize(biomePaletteSize);
    offset += 2;
    
    // 5. dominant_biome_id (2 bytes)
    uint16_t dominantBiome;
    memcpy(&dominantBiome, data + offset, 2);
    section->setDominantBiome(dominantBiome);
    offset += 2;
    
    // 6. reserved2 (32 bytes) - 跳过
    // offset += 32;
    
    return true;
}

bool CrustRegionV4Reader::loadSectionHeader(int32_t sx, int32_t sy, int32_t sz, Section* section) {
    if (!section || !db_ || !db_->isOpen()) {
        return false;
    }
    
    const uint8_t* data = nullptr;
    size_t size = 0;
    
    if (!db_->getSectionHeaderPtr(sx, sy, sz, &data, &size)) {
        return false;
    }
    
    return parseSectionHeader(data, size, section);
}

bool CrustRegionV4Reader::sectionHeaderExists(int32_t sx, int32_t sy, int32_t sz) {
    if (!db_ || !db_->isOpen()) {
        return false;
    }
    return db_->sectionHeaderExists(sx, sy, sz);
}

// ============================================================================
// CrustDatabaseV4 实现
// ============================================================================

CrustDatabaseV4::CrustDatabaseV4() = default;

CrustDatabaseV4::~CrustDatabaseV4() {
    close();
}

bool CrustDatabaseV4::open(const std::string& path, const LMDBOptions& options) {
    path_ = path;
    return db_.open(path, options);
}

void CrustDatabaseV4::close() {
    db_.close();
}

CrustRegionV4Writer CrustDatabaseV4::getWriter(const V4WriterOptions& options) {
    return CrustRegionV4Writer(&db_, options);
}

CrustRegionV4Reader CrustDatabaseV4::getReader() {
    return CrustRegionV4Reader(&db_);
}

} // namespace io
} // namespace crust
