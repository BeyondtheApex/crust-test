/**
 * BenchmarkBackend.cpp - 基准测试数据后端实现
 */

#include "BenchmarkBackend.h"
#include <sstream>
#include <algorithm>
#include <iostream>

namespace fs = std::filesystem;

namespace crust {
namespace gui {

// ============================================================================
// 简单 JSON 值提取 (不依赖第三方库)
// ============================================================================

static std::string extractJsonString(const std::string& json, const std::string& key) {
    std::string search = "\"" + key + "\"";
    auto pos = json.find(search);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + search.size());
    if (pos == std::string::npos) return "";
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return "";
    auto end = json.find('"', pos + 1);
    if (end == std::string::npos) return "";
    return json.substr(pos + 1, end - pos - 1);
}

static int64_t extractJsonInt(const std::string& json, const std::string& key) {
    std::string search = "\"" + key + "\"";
    auto pos = json.find(search);
    if (pos == std::string::npos) return 0;
    pos = json.find(':', pos + search.size());
    if (pos == std::string::npos) return 0;
    // Skip whitespace
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) pos++;
    // Parse number (may start with -)
    std::string num;
    while (pos < json.size() && (std::isdigit(json[pos]) || json[pos] == '-')) {
        num += json[pos++];
    }
    if (num.empty()) return 0;
    try { return std::stoll(num); }
    catch (...) { return 0; }
}

// ============================================================================
// 连接管理
// ============================================================================

bool BenchmarkBackend::connect() {
    if (benchDir_.empty()) return false;
    
    if (!loadMetadata()) {
        std::cerr << "[BenchmarkBackend] Failed to load metadata from " 
                  << benchDir_ << std::endl;
        return false;
    }
    
    scanChunkFiles();
    connected_ = true;
    
    std::cout << "[BenchmarkBackend] Loaded: " << chunks_.size() << " chunks, "
              << "center=(" << meta_.centerX << "," << meta_.centerZ << "), "
              << "radius=" << meta_.radius << std::endl;
    
    return true;
}

void BenchmarkBackend::disconnect() {
    connected_ = false;
    chunks_.clear();
    meta_ = {};
}

// ============================================================================
// 元数据加载
// ============================================================================

bool BenchmarkBackend::loadMetadata() {
    fs::path metaPath = fs::path(benchDir_) / "metadata.json";
    if (!fs::exists(metaPath)) return false;
    
    std::ifstream file(metaPath);
    if (!file.is_open()) return false;
    
    std::stringstream ss;
    ss << file.rdbuf();
    std::string json = ss.str();
    
    meta_.mode = extractJsonString(json, "mode");
    meta_.seed = extractJsonInt(json, "seed");
    meta_.centerX = static_cast<int32_t>(extractJsonInt(json, "centerX"));
    meta_.centerZ = static_cast<int32_t>(extractJsonInt(json, "centerZ"));
    meta_.radius = static_cast<int32_t>(extractJsonInt(json, "radius"));
    meta_.chunkCount = static_cast<int32_t>(extractJsonInt(json, "chunkCount"));
    meta_.chunksWithBeardifier = static_cast<int32_t>(
        extractJsonInt(json, "chunksWithBeardifier"));
    
    return true;
}

// ============================================================================
// 文件扫描
// ============================================================================

void BenchmarkBackend::scanChunkFiles() {
    chunks_.clear();
    
    // Scan block_results (vanilla)
    auto scanDir = [&](const std::string& subdir, auto setter) {
        fs::path dir = fs::path(benchDir_) / subdir;
        if (!fs::is_directory(dir)) return;
        
        for (auto& entry : fs::directory_iterator(dir)) {
            if (!entry.is_regular_file()) continue;
            auto name = entry.path().stem().string();
            if (name.substr(0, 6) != "chunk_") continue;
            
            // Parse chunk_X_Z
            auto rest = name.substr(6);
            auto sep = rest.find('_');
            if (sep == std::string::npos) continue;
            
            try {
                int cx = std::stoi(rest.substr(0, sep));
                int cz = std::stoi(rest.substr(sep + 1));
                auto key = packKey(cx, cz);
                (chunks_[key].*setter) = true;
            } catch (...) {}
        }
    };
    
    scanDir("block_results", &BenchmarkChunkInfo::hasVanilla);
    scanDir("gpu_block_results", &BenchmarkChunkInfo::hasGpu);
    scanDir("beardifier_data", &BenchmarkChunkInfo::hasBeardifier);
    
    // Compute bounds
    bool first = true;
    for (auto& [key, info] : chunks_) {
        int cx = static_cast<int32_t>(key >> 32);
        int cz = static_cast<int32_t>(key & 0xFFFFFFFF);
        if (first) {
            minCx_ = maxCx_ = cx;
            minCz_ = maxCz_ = cz;
            first = false;
        } else {
            minCx_ = std::min(minCx_, cx);
            maxCx_ = std::max(maxCx_, cx);
            minCz_ = std::min(minCz_, cz);
            maxCz_ = std::max(maxCz_, cz);
        }
    }
}

// ============================================================================
// IVoxelSource 查询实现
// ============================================================================

WorldStats BenchmarkBackend::getWorldStats() {
    WorldStats stats{};
    stats.loadedChunks = static_cast<uint32_t>(chunks_.size());
    return stats;
}

void BenchmarkBackend::queryChunkHandles(const int32_t* positions, uint32_t count,
                                          uint32_t* outHandles) {
    for (uint32_t i = 0; i < count; i++) {
        int cx = positions[i * 2];
        int cz = positions[i * 2 + 1];
        outHandles[i] = getChunkHandle(cx, cz);
    }
}

std::vector<ChunkInfo> BenchmarkBackend::getLoadedChunks(
    int32_t minCx, int32_t minCz, int32_t maxCx, int32_t maxCz) {
    std::vector<ChunkInfo> result;
    for (auto& [key, info] : chunks_) {
        int cx = static_cast<int32_t>(key >> 32);
        int cz = static_cast<int32_t>(key & 0xFFFFFFFF);
        if (cx >= minCx && cx <= maxCx && cz >= minCz && cz <= maxCz) {
            ChunkInfo ci;
            ci.cx = cx;
            ci.cz = cz;
            ci.handle = static_cast<uint32_t>(key & 0x7FFFFFFF);
            ci.sectionMask = 0xFFFFFF; // All 24 sections
            result.push_back(ci);
        }
    }
    return result;
}

uint32_t BenchmarkBackend::getChunkHandle(int cx, int cz) const {
    auto key = packKey(cx, cz);
    auto it = chunks_.find(key);
    if (it == chunks_.end()) return INVALID_HANDLE;
    return static_cast<uint32_t>(key & 0x7FFFFFFF); // Non-invalid handle
}

const BenchmarkChunkInfo* BenchmarkBackend::getChunkStatus(int cx, int cz) const {
    auto key = packKey(cx, cz);
    auto it = chunks_.find(key);
    if (it == chunks_.end()) return nullptr;
    return &it->second;
}

} // namespace gui
} // namespace crust

