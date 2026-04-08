/**
 * BenchmarkBackend.h - 基准测试数据后端
 *
 * 从磁盘读取 benchmark 导出的数据 (metadata.json, block_results/, gpu_block_results/ 等)
 * 实现 IVoxelSource 接口，允许 MapPlugin 和图层系统展示 benchmark 数据
 */

#ifndef CRUST_GUI_BENCHMARK_BACKEND_H
#define CRUST_GUI_BENCHMARK_BACKEND_H

#include <crust/gui/IVoxelSource.h>
#include <string>
#include <set>
#include <map>
#include <filesystem>
#include <fstream>

// nlohmann/json 太重 — 自行简单解析

namespace crust {
namespace gui {

/**
 * Benchmark chunk 数据状态
 */
struct BenchmarkChunkInfo {
    bool hasVanilla = false;
    bool hasGpu = false;
    bool hasBeardifier = false;
};

/**
 * Benchmark 元数据
 */
struct BenchmarkMetadata {
    std::string mode;
    int64_t seed = 0;
    int32_t centerX = 0;
    int32_t centerZ = 0;
    int32_t radius = 0;
    int32_t chunkCount = 0;
    int32_t chunksWithBeardifier = 0;
};

/**
 * BenchmarkBackend - 基准测试数据源
 *
 * 只读后端，从 benchmark 导出目录加载数据
 */
class BenchmarkBackend : public IVoxelSource {
public:
    BenchmarkBackend() = default;
    ~BenchmarkBackend() override = default;

    // ========================================================================
    // 路径设置
    // ========================================================================

    /** 设置 benchmark 目录路径 */
    void setBenchmarkDir(const std::string& dir) { benchDir_ = dir; }
    const std::string& getBenchmarkDir() const { return benchDir_; }

    // ========================================================================
    // IVoxelSource 接口 - 连接管理
    // ========================================================================

    bool connect() override;
    void disconnect() override;
    bool isConnected() const override { return connected_; }
    const char* getBackendName() const override { return "Benchmark Data"; }

    // ========================================================================
    // IVoxelSource 接口 - 查询
    // ========================================================================

    WorldStats getWorldStats() override;
    std::vector<PoolStats> getPoolStats() override { return {}; }

    void queryChunkHandles(const int32_t* positions, uint32_t count,
                           uint32_t* outHandles) override;

    std::vector<ChunkInfo> getLoadedChunks(int32_t minCx, int32_t minCz,
                                           int32_t maxCx, int32_t maxCz) override;

    uint32_t getChunkHandle(int cx, int cz) const override;

    // ========================================================================
    // IVoxelSource 接口 - 共享内存 (不支持)
    // ========================================================================

    const SharedBlockRegistry* getBlockRegistry() override { return nullptr; }
    const ChunkColumn* getChunkColumn(uint32_t) override { return nullptr; }
    const Section* getSection(uint32_t) override { return nullptr; }
    const SectionData* getSectionData(uint32_t) override { return nullptr; }
    uint32_t readRawMemory(uint64_t, uint32_t, void*) override { return 0; }

    // ========================================================================
    // Benchmark 专用查询
    // ========================================================================

    const BenchmarkMetadata& getMetadata() const { return meta_; }

    /** 获取指定 chunk 的状态 */
    const BenchmarkChunkInfo* getChunkStatus(int cx, int cz) const;

    /** 获取所有 chunk 坐标和状态 */
    const std::map<int64_t, BenchmarkChunkInfo>& getAllChunks() const { return chunks_; }

    /** chunk 坐标打包 */
    static int64_t packKey(int cx, int cz) {
        return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cz);
    }

    /** 获取边界 */
    void getChunkBounds(int32_t& minCx, int32_t& minCz,
                        int32_t& maxCx, int32_t& maxCz) const {
        minCx = minCx_; minCz = minCz_;
        maxCx = maxCx_; maxCz = maxCz_;
    }

    // ========================================================================
    // GPU 生成进度叠加层
    // ========================================================================

    struct GpuGenOverlay {
        bool active = false;       // 是否正在展示叠加
        int  currentPass = 0;      // 0=pass1, 1=pass2
        int  chunksProcessed = 0;  // 已完成的 chunk 数
        int  totalChunks = 0;      // 总 chunk 数
    };

    GpuGenOverlay& gpuOverlay() { return gpuOverlay_; }
    const GpuGenOverlay& gpuOverlay() const { return gpuOverlay_; }

    /** 根据 metadata 中的 center/radius 和生成顺序，计算 chunk 在生成序列中的索引 (-1 表示不在范围内) */
    int getChunkGenIndex(int cx, int cz) const {
        int dx = cx - meta_.centerX;
        int dz = cz - meta_.centerZ;
        int r = meta_.radius;
        if (dx < -r || dx > r || dz < -r || dz > r) return -1;
        int side = 2 * r + 1;
        return (dx + r) * side + (dz + r);
    }

private:
    GpuGenOverlay gpuOverlay_;
    std::string benchDir_;
    bool connected_ = false;
    BenchmarkMetadata meta_;
    std::map<int64_t, BenchmarkChunkInfo> chunks_;
    int32_t minCx_ = 0, minCz_ = 0, maxCx_ = 0, maxCz_ = 0;

    bool loadMetadata();
    void scanDirectory(const std::string& subdir, 
                       bool BenchmarkChunkInfo::*field);
    void scanChunkFiles();
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_BENCHMARK_BACKEND_H
