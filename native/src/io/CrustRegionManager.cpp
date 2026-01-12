/**
 * CrustRegionManager.cpp - 区域文件管理器实现
 */

// 避免 Windows min/max 宏冲突
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "io/CrustRegionManager.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include <filesystem>
#include <algorithm>

// 使用完整命名空间
using crust::World;
using crust::ChunkColumn;

namespace crust {
namespace io {

// ============================================================================
// 构造/析构
// ============================================================================

RegionManager::RegionManager(const Options& options) 
    : options_(options) {
    
    if (options_.createDirs) {
        ensureDirectoryExists();
    }
}

RegionManager::~RegionManager() {
    clearReaderCache();
}

// ============================================================================
// 一级索引实现
// ============================================================================

std::string RegionManager::getRegionFilePath(int32_t chunkX, int32_t chunkZ) const {
    RegionCoord coord = RegionCoord::fromChunk(chunkX, chunkZ);
    return getRegionFilePath(coord);
}

std::string RegionManager::getRegionFilePath(const RegionCoord& coord) const {
    std::filesystem::path basePath(options_.basePath);
    return (basePath / coord.getFileName()).string();
}

bool RegionManager::regionFileExists(int32_t chunkX, int32_t chunkZ) const {
    return regionFileExists(RegionCoord::fromChunk(chunkX, chunkZ));
}

bool RegionManager::regionFileExists(const RegionCoord& coord) const {
    std::string path = getRegionFilePath(coord);
    return std::filesystem::exists(path);
}

// ============================================================================
// 写入操作
// ============================================================================

bool RegionManager::saveChunk(World* world, int32_t chunkX, int32_t chunkZ) {
    if (!world) return false;
    
    // 单个 chunk 保存需要写入整个区域文件
    // 因为我们使用流式追加格式
    RegionCoord coord = RegionCoord::fromChunk(chunkX, chunkZ);
    return saveRegion(world, coord.x, coord.z) >= 0;
}

int RegionManager::saveRegion(World* world, int32_t regionX, int32_t regionZ) {
    if (!world) return -1;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 清除该区域的 reader 缓存
    RegionCoord coord(regionX, regionZ);
    readerCache_.erase(coord);
    
    std::string filePath = getRegionFilePath(coord);
    
    // 获取区域覆盖的 chunk 范围
    int32_t minCx = coord.getMinChunkX();
    int32_t minCz = coord.getMinChunkZ();
    int32_t maxCx = coord.getMaxChunkX();
    int32_t maxCz = coord.getMaxChunkZ();
    
    try {
        CrustRegionCompressedWriter::Options writerOptions;
        writerOptions.minSectionY = options_.minSectionY;
        writerOptions.maxSectionY = options_.maxSectionY;
        writerOptions.compression = options_.compression;
        writerOptions.includeComplexData = true;
        
        CrustRegionCompressedWriter writer(filePath, writerOptions);
        int count = writer.writeFromWorld(world, minCx, minCz, maxCx, maxCz);
        
        return count;
    } catch (...) {
        return -1;
    }
}

int RegionManager::saveAllChunks(World* world) {
    if (!world) return -1;
    
    // 暂时不支持 - World 没有公开遍历所有 chunk 的方法
    // TODO: 添加 World::forEachColumn 方法或使用其他方式
    // 现在返回 -2 表示不支持
    return -2;
}

int RegionManager::saveChunksInRange(World* world, 
                                      int32_t minCx, int32_t minCz, 
                                      int32_t maxCx, int32_t maxCz) {
    if (!world) return -1;
    
    // 计算涉及的区域范围
    int32_t minRx = chunkToRegion(minCx);
    int32_t minRz = chunkToRegion(minCz);
    int32_t maxRx = chunkToRegion(maxCx);
    int32_t maxRz = chunkToRegion(maxCz);
    
    int totalSaved = 0;
    
    for (int32_t rz = minRz; rz <= maxRz; rz++) {
        for (int32_t rx = minRx; rx <= maxRx; rx++) {
            int saved = saveRegion(world, rx, rz);
            if (saved > 0) {
                totalSaved += saved;
            }
        }
    }
    
    return totalSaved;
}

// ============================================================================
// 读取操作
// ============================================================================

bool RegionManager::loadChunk(World* world, int32_t chunkX, int32_t chunkZ) {
    if (!world) return false;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    RegionCoord coord = RegionCoord::fromChunk(chunkX, chunkZ);
    CrustRegionCompressedReader* reader = getReader(coord);
    if (!reader || !reader->isValid()) {
        return false;
    }
    
    return reader->loadChunkToWorld(world, chunkX, chunkZ);
}

int RegionManager::loadRegion(World* world, int32_t regionX, int32_t regionZ) {
    if (!world) return -1;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    RegionCoord coord(regionX, regionZ);
    CrustRegionCompressedReader* reader = getReader(coord);
    if (!reader || !reader->isValid()) {
        return -1;
    }
    
    return reader->loadToWorld(world);
}

int RegionManager::loadChunksInRange(World* world, 
                                      int32_t minCx, int32_t minCz, 
                                      int32_t maxCx, int32_t maxCz) {
    if (!world) return -1;
    
    // 计算涉及的区域范围
    int32_t minRx = chunkToRegion(minCx);
    int32_t minRz = chunkToRegion(minCz);
    int32_t maxRx = chunkToRegion(maxCx);
    int32_t maxRz = chunkToRegion(maxCz);
    
    int totalLoaded = 0;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (int32_t rz = minRz; rz <= maxRz; rz++) {
        for (int32_t rx = minRx; rx <= maxRx; rx++) {
            RegionCoord coord(rx, rz);
            CrustRegionCompressedReader* reader = getReader(coord);
            if (!reader || !reader->isValid()) {
                continue;
            }
            
            // 只加载在请求范围内的 chunks
            int32_t regionMinCx = coord.getMinChunkX();
            int32_t regionMinCz = coord.getMinChunkZ();
            int32_t regionMaxCx = coord.getMaxChunkX();
            int32_t regionMaxCz = coord.getMaxChunkZ();
            
            // 计算交集
            int32_t loadMinCx = std::max(minCx, regionMinCx);
            int32_t loadMinCz = std::max(minCz, regionMinCz);
            int32_t loadMaxCx = std::min(maxCx, regionMaxCx);
            int32_t loadMaxCz = std::min(maxCz, regionMaxCz);
            
            for (int32_t cz = loadMinCz; cz <= loadMaxCz; cz++) {
                for (int32_t cx = loadMinCx; cx <= loadMaxCx; cx++) {
                    if (reader->loadChunkToWorld(world, cx, cz)) {
                        totalLoaded++;
                    }
                }
            }
        }
    }
    
    return totalLoaded;
}

// ============================================================================
// 查询操作
// ============================================================================

bool RegionManager::chunkExistsInFile(int32_t chunkX, int32_t chunkZ) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    RegionCoord coord = RegionCoord::fromChunk(chunkX, chunkZ);
    CrustRegionCompressedReader* reader = getReader(coord);
    if (!reader || !reader->isValid()) {
        return false;
    }
    
    return reader->getChunkEntry(chunkX, chunkZ) != nullptr;
}

std::vector<std::pair<int32_t, int32_t>> 
RegionManager::getChunksInRegion(int32_t regionX, int32_t regionZ) {
    std::vector<std::pair<int32_t, int32_t>> result;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    RegionCoord coord(regionX, regionZ);
    CrustRegionCompressedReader* reader = getReader(coord);
    if (!reader || !reader->isValid()) {
        return result;
    }
    
    reader->forEachChunk([&result](const ChunkIndexEntry& entry) {
        result.emplace_back(entry.chunkX, entry.chunkZ);
    });
    
    return result;
}

// ============================================================================
// 私有方法
// ============================================================================

CrustRegionCompressedReader* RegionManager::getReader(const RegionCoord& coord) const {
    // 检查缓存
    auto it = readerCache_.find(coord);
    if (it != readerCache_.end()) {
        return it->second.get();
    }
    
    // 创建新的 reader
    std::string path = getRegionFilePath(coord);
    if (!std::filesystem::exists(path)) {
        return nullptr;
    }
    
    auto reader = std::make_unique<CrustRegionCompressedReader>(path);
    if (!reader->isValid()) {
        return nullptr;
    }
    
    CrustRegionCompressedReader* ptr = reader.get();
    readerCache_[coord] = std::move(reader);
    return ptr;
}

void RegionManager::clearReaderCache() {
    readerCache_.clear();
}

bool RegionManager::ensureDirectoryExists() const {
    try {
        std::filesystem::path basePath(options_.basePath);
        if (!std::filesystem::exists(basePath)) {
            std::filesystem::create_directories(basePath);
        }
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace io
} // namespace crust
