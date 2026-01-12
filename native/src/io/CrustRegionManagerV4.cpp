/**
 * CrustRegionManagerV4.cpp - V4 区域文件管理器实现
 * 
 * 基于 LMDB，支持单 chunk 随机读写
 */

// 避免 Windows min/max 宏冲突
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "io/CrustRegionManagerV4.h"
#include "io/CrustRegionV4.h"
#include "io/CrustLMDB.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include <filesystem>
#include <algorithm>

#ifdef _WIN32
#include <windows.h>
#endif

namespace crust {
namespace io {

// ============================================================================
// Windows UTF-8 路径辅助函数
// ============================================================================

#ifdef _WIN32
/**
 * 将 UTF-8 字符串转换为 std::filesystem::path
 * Windows 需要特殊处理 UTF-8 路径
 */
static std::filesystem::path utf8ToPath(const std::string& utf8Path) {
    if (utf8Path.empty()) return {};
    
    // UTF-8 -> UTF-16
    int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
    if (wideLen <= 0) return std::filesystem::path(utf8Path);
    
    std::wstring widePath(wideLen - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, widePath.data(), wideLen);
    
    return std::filesystem::path(widePath);
}
#else
static std::filesystem::path utf8ToPath(const std::string& utf8Path) {
    return std::filesystem::path(utf8Path);
}
#endif

// ============================================================================
// 构造/析构
// ============================================================================

RegionManagerV4::RegionManagerV4(const Options& options) 
    : options_(options) {
    
    if (options_.createDirs) {
        ensureDirectoryExists();
    }
}

RegionManagerV4::~RegionManagerV4() {
    closeAll();
}

// ============================================================================
// 路径管理
// ============================================================================

std::string RegionManagerV4::getRegionDbPath(int32_t chunkX, int32_t chunkZ) const {
    RegionCoord coord = RegionCoord::fromChunk(chunkX, chunkZ);
    return getRegionDbPath(coord);
}

std::string RegionManagerV4::getRegionDbPath(const RegionCoord& coord) const {
    auto basePath = utf8ToPath(options_.basePath);
    auto fullPath = basePath / makeRegionDirNameV4(coord.x, coord.z);
    // 使用 u8string() 保持 UTF-8 编码
    auto u8str = fullPath.u8string();
    return std::string(reinterpret_cast<const char*>(u8str.c_str()), u8str.size());
}

bool RegionManagerV4::regionExists(int32_t chunkX, int32_t chunkZ) const {
    return regionExists(RegionCoord::fromChunk(chunkX, chunkZ));
}

bool RegionManagerV4::regionExists(const RegionCoord& coord) const {
    std::string path = getRegionDbPath(coord);
    auto fsPath = utf8ToPath(path);
    return std::filesystem::exists(fsPath) && std::filesystem::is_directory(fsPath);
}

// ============================================================================
// 辅助方法
// ============================================================================

bool RegionManagerV4::ensureDirectoryExists() const {
    try {
        std::filesystem::create_directories(utf8ToPath(options_.basePath));
        return true;
    } catch (...) {
        return false;
    }
}

bool RegionManagerV4::ensureRegionDirExists(const RegionCoord& coord) const {
    try {
        std::string path = getRegionDbPath(coord);
        std::filesystem::create_directories(utf8ToPath(path));
        return true;
    } catch (...) {
        return false;
    }
}

CrustDatabaseV4* RegionManagerV4::getOrOpenDb(int32_t chunkX, int32_t chunkZ) {
    return getOrOpenDb(RegionCoord::fromChunk(chunkX, chunkZ));
}

CrustDatabaseV4* RegionManagerV4::getOrOpenDb(const RegionCoord& coord) {
    // 检查缓存
    auto it = dbCache_.find(coord);
    if (it != dbCache_.end() && it->second && it->second->isOpen()) {
        return it->second.get();
    }
    
    // 确保目录存在
    ensureRegionDirExists(coord);
    
    // 打开数据库
    std::string dbPath = getRegionDbPath(coord);
    auto db = std::make_unique<CrustDatabaseV4>();
    
    LMDBOptions lmdbOpts;
    lmdbOpts.mapSize = options_.mapSize;
    lmdbOpts.noSync = options_.noSync;
    lmdbOpts.noMetaSync = options_.noSync;
    
    if (!db->open(dbPath, lmdbOpts)) {
        return nullptr;
    }
    
    CrustDatabaseV4* ptr = db.get();
    dbCache_[coord] = std::move(db);
    return ptr;
}

// ============================================================================
// 单 Chunk 操作
// ============================================================================

bool RegionManagerV4::saveChunk(ChunkColumn* chunk) {
    if (!chunk) return false;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(chunk->getChunkX(), chunk->getChunkZ());
    if (!db) return false;
    
    V4WriterOptions writerOpts;
    writerOpts.compression = options_.compression;
    writerOpts.minSectionY = options_.minSectionY;
    writerOpts.maxSectionY = options_.maxSectionY;
    writerOpts.includeComplexData = true;
    
    CrustRegionV4Writer writer(&db->database(), writerOpts);
    return writer.writeChunk(chunk);
}

bool RegionManagerV4::loadChunk(World* world, int32_t chunkX, int32_t chunkZ) {
    if (!world) return false;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(chunkX, chunkZ);
    if (!db) return false;
    
    CrustRegionV4Reader reader(&db->database());
    return reader.loadChunkToWorld(world, chunkX, chunkZ);
}

bool RegionManagerV4::chunkExists(int32_t chunkX, int32_t chunkZ) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(chunkX, chunkZ);
    if (!db) return false;
    
    CrustRegionV4Reader reader(&db->database());
    return reader.chunkExists(chunkX, chunkZ);
}

bool RegionManagerV4::deleteChunk(int32_t chunkX, int32_t chunkZ) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(chunkX, chunkZ);
    if (!db) return false;
    
    return db->database().del(chunkX, chunkZ);
}

// ============================================================================
// 单 Section 操作 (按需加载)
// ============================================================================

bool RegionManagerV4::loadSection(World* world, int32_t cx, int8_t sy, int32_t cz) {
    if (!world) return false;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(cx, cz);
    if (!db) return false;
    
    V4ReaderOptions readerOpts;
    readerOpts.minSectionY = options_.minSectionY;
    readerOpts.maxSectionY = options_.maxSectionY;
    
    CrustRegionV4Reader reader(&db->database(), readerOpts);
    
    // 检查 Section 是否存在
    if (!reader.sectionExists(cx, sy, cz)) {
        return false;
    }
    
    // 获取或创建 Section
    Section* section = world->getOrCreateSection(cx, sy, cz);
    if (!section) return false;
    
    // 从 LMDB 加载数据到 Section
    return reader.loadSection(cx, sy, cz, section, 
                               world->getContext().getSectionDataPool(),
                               world->getContext().getComplexDataStore(),
                               world->getContext().getBlobStore(),
                               world->getContext().getEntityRegistry(),
                               world->getContext().getBlockEntityRegistry());
}

bool RegionManagerV4::sectionExists(int32_t cx, int8_t sy, int32_t cz) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(cx, cz);
    if (!db) return false;
    
    CrustRegionV4Reader reader(&db->database());
    return reader.sectionExists(cx, sy, cz);
}

// ============================================================================
// 批量操作
// ============================================================================

bool RegionManagerV4::saveChunkFromWorld(World* world, int32_t chunkX, int32_t chunkZ) {
    if (!world) return false;
    
    ChunkColumn* chunk = world->getColumn(chunkX, chunkZ);
    if (!chunk) return false;
    
    return saveChunk(chunk);
}

int RegionManagerV4::saveRegion(World* world, int32_t regionX, int32_t regionZ) {
    if (!world) return -1;
    
    RegionCoord coord(regionX, regionZ);
    int32_t minCx = coord.getMinChunkX();
    int32_t minCz = coord.getMinChunkZ();
    int32_t maxCx = coord.getMaxChunkX();
    int32_t maxCz = coord.getMaxChunkZ();
    
    return saveChunksInRange(world, minCx, minCz, maxCx, maxCz);
}

int RegionManagerV4::saveChunksInRange(World* world, int32_t minCx, int32_t minCz, 
                                        int32_t maxCx, int32_t maxCz) {
    if (!world) return -1;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    int count = 0;
    
    for (int32_t cz = minCz; cz <= maxCz; ++cz) {
        for (int32_t cx = minCx; cx <= maxCx; ++cx) {
            ChunkColumn* chunk = world->getColumn(cx, cz);
            if (!chunk) continue;
            
            CrustDatabaseV4* db = getOrOpenDb(cx, cz);
            if (!db) continue;
            
            V4WriterOptions writerOpts;
            writerOpts.compression = options_.compression;
            writerOpts.minSectionY = options_.minSectionY;
            writerOpts.maxSectionY = options_.maxSectionY;
            writerOpts.includeComplexData = true;
            
            CrustRegionV4Writer writer(&db->database(), writerOpts);
            if (writer.writeChunk(chunk)) {
                ++count;
            }
        }
    }
    
    return count;
}

int RegionManagerV4::loadRegion(World* world, int32_t regionX, int32_t regionZ) {
    if (!world) return -1;
    
    RegionCoord coord(regionX, regionZ);
    int32_t minCx = coord.getMinChunkX();
    int32_t minCz = coord.getMinChunkZ();
    int32_t maxCx = coord.getMaxChunkX();
    int32_t maxCz = coord.getMaxChunkZ();
    
    return loadChunksInRange(world, minCx, minCz, maxCx, maxCz);
}

int RegionManagerV4::loadChunksInRange(World* world, int32_t minCx, int32_t minCz, 
                                        int32_t maxCx, int32_t maxCz) {
    if (!world) return -1;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    int count = 0;
    
    for (int32_t cz = minCz; cz <= maxCz; ++cz) {
        for (int32_t cx = minCx; cx <= maxCx; ++cx) {
            CrustDatabaseV4* db = getOrOpenDb(cx, cz);
            if (!db) continue;
            
            CrustRegionV4Reader reader(&db->database());
            if (reader.loadChunkToWorld(world, cx, cz)) {
                ++count;
            }
        }
    }
    
    return count;
}

// ============================================================================
// 查询操作
// ============================================================================

std::vector<std::pair<int32_t, int32_t>> RegionManagerV4::getChunksInRegion(
    int32_t regionX, int32_t regionZ) {
    
    std::vector<std::pair<int32_t, int32_t>> result;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    RegionCoord coord(regionX, regionZ);
    CrustDatabaseV4* db = getOrOpenDb(coord);
    if (!db) return result;
    
    // 使用 forEachChunkMeta 遍历所有 ChunkMeta
    db->database().forEachChunkMeta([&result](int32_t cx, int32_t cz) -> bool {
        result.emplace_back(cx, cz);
        return true;  // 继续遍历
    });
    
    return result;
}

bool RegionManagerV4::chunkMetaExists(int32_t chunkX, int32_t chunkZ) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    CrustDatabaseV4* db = getOrOpenDb(chunkX, chunkZ);
    if (!db) return false;
    
    return db->database().chunkMetaExists(chunkX, chunkZ);
}

// ============================================================================
// 缓存管理
// ============================================================================

void RegionManagerV4::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (auto& pair : dbCache_) {
        if (pair.second && pair.second->isOpen()) {
            pair.second->sync();
        }
    }
}

void RegionManagerV4::closeRegion(int32_t regionX, int32_t regionZ) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    RegionCoord coord(regionX, regionZ);
    auto it = dbCache_.find(coord);
    if (it != dbCache_.end()) {
        it->second->close();
        dbCache_.erase(it);
    }
}

void RegionManagerV4::closeAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (auto& pair : dbCache_) {
        if (pair.second) {
            pair.second->close();
        }
    }
    dbCache_.clear();
}

} // namespace io
} // namespace crust
