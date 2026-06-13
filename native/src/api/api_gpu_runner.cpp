/**
 * api_gpu_runner.cpp - GPU 世界生成 Runner 实现
 *
 * 从 benchmark 目录读取配置和 IR，初始化 WorldGenerator，
 * 在后台线程执行世界生成，支持进度查询和结果导出。
 */

#ifdef CRUST_USE_VULKAN

#include "api/gpu_runner_api.h"
#include "gpu/GpuModule.h"
#include "gpu/WorldGenerator.h"
#include "memory/SectionData.h"
#include "generator/density_ir.h"
#include "world/World.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

using namespace crust::gpu;
using namespace crust::generator;
using crust::SectionData;
using crust::SectionHeader;

// ============================================================================
// JSON 辅助 (简单值解析，与测试代码一致)
// ============================================================================

static std::string jsonValue(const std::string &json, const std::string &key) {
    std::string sk = "\"" + key + "\":";
    auto pos = json.find(sk);
    if (pos == std::string::npos) return "";
    pos += sk.size();
    while (pos < json.size() && json[pos] == ' ') pos++;
    if (pos >= json.size()) return "";
    if (json[pos] == '"') {
        auto end = json.find('"', pos + 1);
        return end == std::string::npos ? "" : json.substr(pos + 1, end - pos - 1);
    }
    auto end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n') end++;
    return json.substr(pos, end - pos);
}

static int64_t jsonInt64(const std::string &j, const std::string &k) {
    auto v = jsonValue(j, k);
    if (v.empty()) return 0;
    try { return std::stoll(v); } catch (...) { return 0; }
}

static int jsonInt(const std::string &j, const std::string &k) {
    auto v = jsonValue(j, k);
    if (v.empty()) return 0;
    try { return std::stoi(v); } catch (...) { return 0; }
}

static int32_t jsonNestedInt(const std::string &json,
                             const std::string &section, const std::string &field) {
    auto sp = json.find("\"" + section + "\":");
    if (sp == std::string::npos) return 0;
    auto se = json.find("}", sp);
    if (se == std::string::npos) return 0;
    auto sub = json.substr(sp, se - sp);
    auto fk = "\"" + field + "\":";
    auto fp = sub.find(fk);
    if (fp == std::string::npos) return 0;
    fp += fk.size();
    while (fp < sub.size() && sub[fp] == ' ') fp++;
    bool neg = false;
    if (fp < sub.size() && sub[fp] == '-') { neg = true; fp++; }
    auto fe = fp;
    while (fe < sub.size() && std::isdigit(sub[fe])) fe++;
    if (fe == fp) return 0;
    int64_t val = std::stoll(sub.substr(fp, fe - fp));
    return static_cast<int32_t>(neg ? -val : val);
}

static uint16_t parseBlockId(const std::string &json, const std::string &name) {
    auto v = jsonValue(json, name);
    if (v.empty()) return 0;
    try { return static_cast<uint16_t>(std::stoi(v)); } catch (...) { return 0; }
}

// ============================================================================
// 二进制文件加载
// ============================================================================

static std::vector<uint8_t> loadBinaryFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return {};
    auto sz = f.tellg();
    if (sz <= 0) return {};
    f.seekg(0);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    f.read(reinterpret_cast<char *>(buf.data()), sz);
    return buf;
}

static std::unique_ptr<DensityIR> loadDensityIRFromDir(const std::string &dir,
                                                        const std::string &name) {
    auto data = loadBinaryFile(dir + "/" + name + ".bin");
    if (data.empty()) return nullptr;
    return DensityIR::fromBinary(data.data(), data.size());
}

static BiomeSearchTree loadBiomeSearchTree(const std::string &path) {
    BiomeSearchTree tree;
    auto data = loadBinaryFile(path);
    if (data.empty() || data.size() % sizeof(BiomeEntry) != 0) return tree;
    size_t n = data.size() / sizeof(BiomeEntry);
    tree.entries.resize(n);
    std::memcpy(tree.entries.data(), data.data(), data.size());
    return tree;
}

// ============================================================================
// IR 常量节点创建
// ============================================================================

static std::unique_ptr<DensityIR> createConstantDensityIR(double value) {
    auto ir = std::make_unique<DensityIR>();
    IRNode node;
    std::memset(&node, 0, sizeof(node));
    node.type = IRNodeType::Constant;
    node.child1 = node.child2 = node.child3 = node.child4 = 0xFFFFFFFF;
    node.data.constant.value = value;
    ir->nodes.push_back(node);
    ir->rootIndex = 0;
    return ir;
}

// ============================================================================
// Seed 计算 (Xoroshiro128)
// ============================================================================

static uint64_t mixStafford13(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static uint64_t rotl64(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

static uint64_t xoroshiroNext(uint64_t &lo, uint64_t &hi) {
    uint64_t result = rotl64(lo + hi, 17) + lo;
    hi ^= lo;
    lo = rotl64(lo, 49) ^ hi ^ (hi << 21);
    hi = rotl64(hi, 28);
    return result;
}

struct AquiferSeeds { uint32_t loX, loY, hiX, hiY; };

static AquiferSeeds computeAquiferSeeds(int64_t worldSeed) {
    constexpr uint64_t SILVER = 7640891576956012809ULL;
    constexpr uint64_t GOLDEN = 0x9E3779B97F4A7C15ULL;
    uint64_t i = static_cast<uint64_t>(worldSeed) ^ SILVER;
    uint64_t j = i + GOLDEN;
    uint64_t sLo = mixStafford13(i);
    uint64_t sHi = mixStafford13(j);
    constexpr uint64_t hash_lo = 0x7bb15cc403c6ace6ULL;
    constexpr uint64_t hash_hi = 0x0bdd56bc9d232691ULL;
    uint64_t xLo = sLo ^ hash_lo;
    uint64_t xHi = sHi ^ hash_hi;
    if (xLo == 0 && xHi == 0) { xLo = GOLDEN; xHi = SILVER; }
    uint64_t r1 = xoroshiroNext(xLo, xHi);
    uint64_t r2 = xoroshiroNext(xLo, xHi);
    return {uint32_t(r1), uint32_t(r1 >> 32), uint32_t(r2), uint32_t(r2 >> 32)};
}

// ============================================================================
// Benchmark 配置结构
// ============================================================================

struct BlockStateIdMap {
    uint16_t air = 0, stone = 1, deepslate = 2, bedrock = 3;
    uint16_t water = 4, lava = 5;
    uint16_t copperOre = 6, rawCopperBlock = 7, granite = 8;
    uint16_t deepslateIronOre = 9, rawIronBlock = 10, tuff = 11;
    bool loaded = false;
};

struct PositionalRandomSeeds {
    uint32_t seedLoX = 0, seedLoY = 0, seedHiX = 0, seedHiY = 0;
    bool loaded = false;
};

struct RunnerBenchmarkConfig {
    bool valid = false;
    std::string benchmarkDir;
    int64_t seed = 0;
    int centerX = 0, centerZ = 0, radius = 0, chunkCount = 0;
    BlockStateIdMap blockIds;
    PositionalRandomSeeds aquiferSeeds, oreSeeds;
};

static RunnerBenchmarkConfig loadBenchmarkConfig(const std::string &dir) {
    RunnerBenchmarkConfig cfg;
    cfg.benchmarkDir = dir;
    std::ifstream mf(dir + "/metadata.json");
    if (!mf.is_open()) return cfg;
    std::string meta((std::istreambuf_iterator<char>(mf)), {});
    mf.close();
    cfg.seed = jsonInt64(meta, "seed");
    cfg.centerX = jsonInt(meta, "centerX");
    cfg.centerZ = jsonInt(meta, "centerZ");
    cfg.radius = jsonInt(meta, "radius");
    cfg.chunkCount = jsonInt(meta, "chunkCount");

    std::ifstream rf(dir + "/ir/blockStateRegistry.json");
    if (rf.is_open()) {
        std::string reg((std::istreambuf_iterator<char>(rf)), {});
        rf.close();
        auto &b = cfg.blockIds;
        b.air = parseBlockId(reg, "air");
        b.stone = parseBlockId(reg, "stone");
        b.bedrock = parseBlockId(reg, "bedrock");
        b.water = parseBlockId(reg, "water");
        b.lava = parseBlockId(reg, "lava");
        b.copperOre = parseBlockId(reg, "copper_ore");
        b.rawCopperBlock = parseBlockId(reg, "raw_copper_block");
        b.granite = parseBlockId(reg, "granite");
        b.deepslateIronOre = parseBlockId(reg, "deepslate_iron_ore");
        b.rawIronBlock = parseBlockId(reg, "raw_iron_block");
        b.tuff = parseBlockId(reg, "tuff");
        b.loaded = true;

        auto &aq = cfg.aquiferSeeds;
        aq.seedLoX = uint32_t(jsonNestedInt(reg, "aquiferSeed", "seedLoX"));
        aq.seedLoY = uint32_t(jsonNestedInt(reg, "aquiferSeed", "seedLoY"));
        aq.seedHiX = uint32_t(jsonNestedInt(reg, "aquiferSeed", "seedHiX"));
        aq.seedHiY = uint32_t(jsonNestedInt(reg, "aquiferSeed", "seedHiY"));
        aq.loaded = reg.find("\"aquiferSeed\":") != std::string::npos
                 && reg.find("\"aquiferSeed\": null") == std::string::npos;

        auto &ore = cfg.oreSeeds;
        ore.seedLoX = uint32_t(jsonNestedInt(reg, "oreSeed", "seedLoX"));
        ore.seedLoY = uint32_t(jsonNestedInt(reg, "oreSeed", "seedLoY"));
        ore.seedHiX = uint32_t(jsonNestedInt(reg, "oreSeed", "seedHiX"));
        ore.seedHiY = uint32_t(jsonNestedInt(reg, "oreSeed", "seedHiY"));
        ore.loaded = reg.find("\"oreSeed\":") != std::string::npos
                  && reg.find("\"oreSeed\": null") == std::string::npos;
    }
    cfg.valid = (cfg.seed != 0 || cfg.chunkCount > 0) && fs::exists(dir + "/ir");
    return cfg;
}

// ============================================================================
// GpuWorldRunner — 主运行器类
// ============================================================================

class GpuWorldRunner {
public:
    explicit GpuWorldRunner(const std::string &benchDir)
        : benchDir_(benchDir) {
        config_ = loadBenchmarkConfig(benchDir);
    }

    ~GpuWorldRunner() {
        stop();
    }

    bool isValid() const { return config_.valid; }
    int getStatus() const { return status_.load(std::memory_order_relaxed); }
    const char* getError() const { return errorMsg_.c_str(); }
    void setMode(int mode) { mode_ = mode; }
    void setRecordTasks(bool enable) { recordTasks_ = enable; }

    void getProgress(CrustRunnerProgress *out) const {
        out->status = status_.load(std::memory_order_relaxed);
        out->phase = phase_.load(std::memory_order_relaxed);
        out->chunksProcessed = chunksProcessed_.load(std::memory_order_relaxed);
        out->totalChunks = totalChunks_.load(std::memory_order_relaxed);
        out->currentBatch = currentBatch_.load(std::memory_order_relaxed);
        out->totalBatches = totalBatches_.load(std::memory_order_relaxed);
        out->elapsedMs = elapsedMs_.load(std::memory_order_relaxed);
        out->pass1ThroughputChunks = pass1Throughput_.load(std::memory_order_relaxed);
        out->pass2ThroughputChunks = pass2Throughput_.load(std::memory_order_relaxed);
        out->nonAirBlocks = nonAirBlocks_.load(std::memory_order_relaxed);
        out->nonAirPercent = nonAirPercent_.load(std::memory_order_relaxed);
    }

    bool start() {
        int expected = CRUST_RUNNER_IDLE;
        if (!status_.compare_exchange_strong(expected, CRUST_RUNNER_RUNNING))
            return false;
        workerThread_ = std::thread(&GpuWorldRunner::runGeneration, this);
        return true;
    }

    void stop() {
        if (workerThread_.joinable())
            workerThread_.join();
    }

private:
    std::string benchDir_;
    RunnerBenchmarkConfig config_;
    std::thread workerThread_;
    std::string errorMsg_;
    int mode_ = CRUST_MODE_BOTH_PASSES;

    // 原子进度
    std::atomic<int> status_{CRUST_RUNNER_IDLE};
    std::atomic<int32_t> phase_{CRUST_PHASE_NONE};
    std::atomic<int32_t> chunksProcessed_{0};
    std::atomic<int32_t> totalChunks_{0};
    std::atomic<int32_t> currentBatch_{0};
    std::atomic<int32_t> totalBatches_{0};
    std::atomic<double> elapsedMs_{0.0};
    std::atomic<double> pass1Throughput_{0.0};
    std::atomic<double> pass2Throughput_{0.0};
    std::atomic<uint64_t> nonAirBlocks_{0};
    std::atomic<double> nonAirPercent_{0.0};
    uint32_t nextBatchId_{1};
    bool recordTasks_ = false;

    // 任务记录: chunk → taskId 映射 (仅 Pass 0 期间填充)
    struct ChunkTaskEntry {
        int32_t chunkX, chunkZ;
        uint32_t taskId;
    };
    std::vector<ChunkTaskEntry> taskIndex_;

    void setError(const std::string &msg) {
        errorMsg_ = msg;
        status_.store(CRUST_RUNNER_ERROR, std::memory_order_release);
    }

    /**
     * 导出单个批次的任务信息到 bin 文件
     * 直接序列化实际送入 GPU 的 SectionRequest 坐标数据
     * 格式:
     *   [0x00] uint32_t magic = 0x4B534443 ("CDSK")
     *   [0x04] uint32_t version = 1
     *   [0x08] uint32_t taskId
     *   [0x0C] uint32_t sectionCount  (实际提交给 GPU 的 section 数)
     *   [0x10] int64_t  timestamp (epoch ms)
     *   [0x18] 每个 section: { int32_t chunkX, int32_t chunkZ, int32_t sectionY, int32_t reserved }
     */
    void dumpTaskBatch(uint32_t taskId,
                       const std::vector<WorldGenerator::SectionRequest>& reqs) {
        std::string dumpDir = benchDir_ + "/task_dumps";
        fs::create_directories(dumpDir);

        char fname[64];
        snprintf(fname, sizeof(fname), "task_%06u.bin", taskId);
        std::string path = dumpDir + "/" + fname;

        std::ofstream f(path, std::ios::binary);
        if (!f) return;

        // Header
        uint32_t magic = 0x4B534443u; // "CDSK"
        uint32_t version = 1;
        auto now = std::chrono::system_clock::now();
        int64_t timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        uint32_t sc = static_cast<uint32_t>(reqs.size());

        f.write(reinterpret_cast<const char*>(&magic), 4);
        f.write(reinterpret_cast<const char*>(&version), 4);
        f.write(reinterpret_cast<const char*>(&taskId), 4);
        f.write(reinterpret_cast<const char*>(&sc), 4);
        f.write(reinterpret_cast<const char*>(&timestamp), 8);

        // Section entries (直接从 SectionRequest 序列化坐标)
        for (auto& sr : reqs) {
            int32_t cx = sr.chunkX, cz = sr.chunkZ, sy = sr.sectionY;
            int32_t reserved = 0;
            f.write(reinterpret_cast<const char*>(&cx), 4);
            f.write(reinterpret_cast<const char*>(&cz), 4);
            f.write(reinterpret_cast<const char*>(&sy), 4);
            f.write(reinterpret_cast<const char*>(&reserved), 4);
        }
    }

    /**
     * 写出 task_index.csv — chunk 数据文件与任务文件的对应关系
     * 格式: chunkX,chunkZ,taskId,data_bin,task_bin
     */
    void writeTaskIndex() {
        std::string path = benchDir_ + "/task_dumps/task_index.csv";
        std::ofstream f(path);
        if (!f) return;

        f << "chunkX,chunkZ,taskId,data_bin,task_bin\n";
        for (auto& e : taskIndex_) {
            char dataBin[128], taskBin[64];
            snprintf(dataBin, sizeof(dataBin), "chunk_%d_%d.bin", e.chunkX, e.chunkZ);
            snprintf(taskBin, sizeof(taskBin), "task_%06u.bin", e.taskId);
            f << e.chunkX << "," << e.chunkZ << ","
              << e.taskId << ","
              << dataBin << ","
              << taskBin << "\n";
        }
    }

    void runGeneration() {
        auto t0 = std::chrono::high_resolution_clock::now();

        // Step 1: GPU 初始化
        phase_.store(CRUST_PHASE_GPU_INIT, std::memory_order_relaxed);
        if (initializeGpuSystem() != GpuResult::Success) {
            setError("GPU initialization failed");
            return;
        }

        bool success = false;
        // 确保 GPU 清理
        auto cleanup = [&]() {
            shutdownGpuSystem();
            if (!success)
                status_.store(CRUST_RUNNER_ERROR, std::memory_order_release);
        };

        // Step 2: 加载 IR
        phase_.store(CRUST_PHASE_LOADING_IR, std::memory_order_relaxed);
        std::string irDir = benchDir_ + "/ir";
        auto loadVEIRs = [&]() {
            struct VESet { std::unique_ptr<DensityIR> irs[VE_IR_COUNT]; };
            VESet set;
            set.irs[0] = loadDensityIRFromDir(irDir, "temperature");
            set.irs[1] = loadDensityIRFromDir(irDir, "vegetation");
            set.irs[2] = loadDensityIRFromDir(irDir, "continents");
            set.irs[3] = loadDensityIRFromDir(irDir, "erosion");
            set.irs[4] = loadDensityIRFromDir(irDir, "ridges");
            set.irs[5] = createConstantDensityIR(0.0);
            set.irs[6] = createConstantDensityIR(0.0);
            set.irs[7] = loadDensityIRFromDir(irDir, "preliminarySurfaceLevel");
            if (!set.irs[7]) set.irs[7] = loadDensityIRFromDir(irDir, "offset");
            set.irs[8] = loadDensityIRFromDir(irDir, "lavaNoise");
            if (!set.irs[8]) set.irs[8] = createConstantDensityIR(0.0);
            set.irs[9] = loadDensityIRFromDir(irDir, "fluidLevelFloodednessNoise");
            if (!set.irs[9]) set.irs[9] = createConstantDensityIR(0.0);
            return set;
        };
        auto veSet = loadVEIRs();

        auto finalDensity = loadDensityIRFromDir(irDir, "finalDensity");
        if (!finalDensity) { setError("Failed to load finalDensity IR"); cleanup(); return; }
        auto barrierNoise = loadDensityIRFromDir(irDir, "barrierNoise");
        auto floodedness  = loadDensityIRFromDir(irDir, "fluidLevelFloodednessNoise");
        auto fluidSpread  = loadDensityIRFromDir(irDir, "fluidLevelSpreadNoise");
        auto lavaNoise    = loadDensityIRFromDir(irDir, "lavaNoise");
        auto veinToggle   = loadDensityIRFromDir(irDir, "veinToggle");
        auto veinRidged   = loadDensityIRFromDir(irDir, "veinRidged");
        auto veinGap      = loadDensityIRFromDir(irDir, "veinGap");
        auto depth        = loadDensityIRFromDir(irDir, "depth");
        auto biomeTree    = loadBiomeSearchTree(irDir + "/biomeSearchTree.bin");

        // Step 3: 配置 WorldGenerator
        phase_.store(CRUST_PHASE_CONFIGURING, std::memory_order_relaxed);
        WorldGenerator gen;
        WorldgenPipelineSpec spec{};
        spec.minY = -64; spec.maxY = 320; spec.height = 384;
        spec.seaLevel = 63; spec.lavaLevel = -54;
        spec.noiseSizeHorizontal = 1; spec.noiseSizeVertical = 2;
        spec.worldSeed = config_.seed;
        spec.options.enableAquifer = true;
        spec.options.enableOreVein = true;
        spec.options.enableBiomeOutput = true;
        spec.options.enableBlockGeneration = true;
        spec.maxColumnsPerBatch = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
        spec.maxColumnsPerCall = spec.maxColumnsPerBatch;
        spec.regionPoolCapacity = spec.maxColumnsPerBatch * 6;
        spec.veBatchSize = 16;

        if (config_.aquiferSeeds.loaded) {
            spec.aquiferSeeds = {config_.aquiferSeeds.seedLoX, config_.aquiferSeeds.seedLoY,
                                 config_.aquiferSeeds.seedHiX, config_.aquiferSeeds.seedHiY};
        } else {
            auto as = computeAquiferSeeds(config_.seed);
            spec.aquiferSeeds = {as.loX, as.loY, as.hiX, as.hiY};
        }
        if (config_.oreSeeds.loaded) {
            spec.oreVeinSeeds = {config_.oreSeeds.seedLoX, config_.oreSeeds.seedLoY,
                                 config_.oreSeeds.seedHiX, config_.oreSeeds.seedHiY};
        }
        WorldgenInitDesc initDesc;
        initDesc.spec = spec;

        // Block IDs
        WorldGeneratorBlockIds blk{};
        if (config_.blockIds.loaded) {
            blk.air = config_.blockIds.air;
            blk.stone = config_.blockIds.stone;
            blk.bedrock = config_.blockIds.bedrock;
            blk.water = config_.blockIds.water;
            blk.lava = config_.blockIds.lava;
            blk.copperOre = config_.blockIds.copperOre;
            blk.rawCopperBlock = config_.blockIds.rawCopperBlock;
            blk.granite = config_.blockIds.granite;
            blk.deepslateIronOre = config_.blockIds.deepslateIronOre;
            blk.rawIronBlock = config_.blockIds.rawIronBlock;
            blk.tuff = config_.blockIds.tuff;
        } else {
            blk = {0, 1, 2, 3, 4, 5, 0, 0, 0, 0, 0, 0};
        }
        initDesc.blockIds = blk;

        // IRs
        const DensityIR *veIRs[VE_IR_COUNT];
        for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
            veIRs[i] = veSet.irs[i].get();
        for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
            initDesc.irs[i] = veIRs[i];
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::FinalDensity)] = finalDensity.get();
        if (depth) initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::Depth)] = depth.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::BarrierNoise)] = barrierNoise.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::Floodedness)] = floodedness.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::FluidSpread)] = fluidSpread.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::LavaNoise)] = lavaNoise.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinToggle)] = veinToggle.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinRidged)] = veinRidged.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinGap)] = veinGap.get();
        initDesc.biomeSearchTree = std::move(biomeTree);

        // Initialize
        phase_.store(CRUST_PHASE_COMPILING, std::memory_order_relaxed);
        if (gen.initialize(std::move(initDesc)) != GpuResult::Success) {
            setError("WorldGenerator initialize failed");
            cleanup();
            return;
        }
        gen.initTripleBuffering();

        // Step 4: 生成 chunk 列表
        struct ChunkPos { int32_t x, z; };
        std::vector<ChunkPos> allChunks;
        const int32_t radius = config_.radius > 0 ? config_.radius : 32;
        const int32_t cx = config_.centerX, cz = config_.centerZ;
        const int32_t side = 2 * radius + 1;
        allChunks.reserve(size_t(side) * side);
        for (int32_t dx = -radius; dx <= radius; ++dx)
            for (int32_t dz = -radius; dz <= radius; ++dz)
                allChunks.push_back({cx + dx, cz + dz});

        totalChunks_.store(static_cast<int32_t>(allChunks.size()), std::memory_order_relaxed);

        const int32_t sectionsPerCol = spec.sectionsPerColumn();
        const size_t batchChunks = spec.maxColumnsPerBatch;
        const size_t nBatches = (allChunks.size() + batchChunks - 1) / batchChunks;
        totalBatches_.store(static_cast<int32_t>(nBatches), std::memory_order_relaxed);

        // 使用 World + ChunkColumn 分页池管理（与游戏环境一致）
        crust::World world(0, false, "GpuRunner");

        // Step 5+6: 双 Pass 循环 (与测试一致)
        // Pass 0: Output + Statistics (导出文件)
        // Pass 1: Pure Performance (不导出，纯测速)
        std::string blockResultsDir = benchDir_ + "/gpu_block_results";
        std::string biomeResultsDir = benchDir_ + "/gpu_biome_results";
        fs::create_directories(blockResultsDir);
        fs::create_directories(biomeResultsDir);

        uint64_t totalSections = allChunks.size() * sectionsPerCol;

        struct PassStats {
            double totalTimeMs = 0;
            size_t sectionsCompleted = 0;
            uint64_t nonAirBlocks = 0;
        };
        PassStats passStats[2];

        // 根据模式决定运行哪些 pass
        int passStart = 0, passEnd = 2;
        if (mode_ == CRUST_MODE_PASS1_ONLY) passEnd = 1;
        else if (mode_ == CRUST_MODE_PASS2_ONLY) passStart = 1;

        for (int pass = passStart; pass < passEnd; ++pass) {
            // executeSectionsPipelined 内部自动调度 VE 预计算，无需手动调用

            // Section 批处理
            phase_.store(pass == 0 ? CRUST_PHASE_PASS1_GEN : CRUST_PHASE_PASS2_PERF,
                         std::memory_order_relaxed);
            // Pass2 或模式起始时 重置进度计数器
            if (pass > passStart) {
                chunksProcessed_.store(0, std::memory_order_relaxed);
                currentBatch_.store(0, std::memory_order_relaxed);
            }
            auto tSec0 = std::chrono::high_resolution_clock::now();
            size_t totalCompleted = 0;
            uint64_t nonAir = 0;

            for (size_t bStart = 0; bStart < allChunks.size(); bStart += batchChunks) {
                size_t bEnd = (std::min)(bStart + batchChunks, allChunks.size());
                size_t bCount = bEnd - bStart;
                currentBatch_.store(static_cast<int32_t>(bStart / batchChunks),
                                    std::memory_order_relaxed);

                // 从 World 池分配 ChunkColumn（与游戏环境一致）
                std::vector<crust::ChunkColumn*> batchColumns(bCount);
                for (size_t ci = 0; ci < bCount; ++ci) {
                    batchColumns[ci] = world.getOrCreateColumn(
                        allChunks[bStart + ci].x, allChunks[bStart + ci].z);
                }

                // 确保每个 section 已 inflate（分配 SectionData）
                const int32_t minSY = spec.minSectionY();
                for (size_t ci = 0; ci < bCount; ++ci) {
                    for (int32_t sy = 0; sy < sectionsPerCol; ++sy) {
                        batchColumns[ci]->getOrCreateSection(minSY + sy);
                        batchColumns[ci]->ensureSectionInflated(minSY + sy);
                    }
                }

                // Build requests（指向 ChunkColumn 的 SectionData）
                std::vector<WorldGenerator::SectionRequest> batchReqs;
                batchReqs.reserve(bCount * sectionsPerCol);
                for (size_t ci = 0; ci < bCount; ++ci) {
                    for (int32_t sy = 0; sy < sectionsPerCol; ++sy) {
                        SectionData *sd = batchColumns[ci]->getSectionData(minSY + sy);
                        WorldGenerator::SectionRequest sr{};
                        sr.chunkX = allChunks[bStart + ci].x;
                        sr.chunkZ = allChunks[bStart + ci].z;
                        sr.sectionY = minSY + sy;
                        sr.outputBlocks = sd ? sd->blocks : nullptr;
                        sr.outputBiomes = nullptr;
                        sr.outputHeader = sd ? &sd->header : nullptr;
                        batchReqs.push_back(sr);
                    }
                }

                // Execute
                size_t completed = gen.executeSectionsPipelined(batchReqs);
                totalCompleted += completed;

                // 标记 lastGpuTaskId: 数据已写入 section 内存
                if (completed > 0) {
                    uint32_t batchId = nextBatchId_++;
                    for (size_t ci = 0; ci < bCount; ++ci) {
                        if (batchColumns[ci])
                            batchColumns[ci]->setLastGpuTaskId(batchId);
                    }

                    // 任务记录 (仅 pass 0: 生成+导出)
                    if (recordTasks_ && pass == 0) {
                        dumpTaskBatch(batchId, batchReqs);
                        for (size_t ci = 0; ci < bCount; ++ci) {
                            taskIndex_.push_back({
                                allChunks[bStart + ci].x,
                                allChunks[bStart + ci].z,
                                batchId});
                        }
                    }
                }

                // Count non-air blocks（从 ChunkColumn 的 SectionData 读取）
                for (size_t ci = 0; ci < bCount; ++ci) {
                    for (int32_t sy = 0; sy < sectionsPerCol; ++sy) {
                        SectionData *sd = batchColumns[ci]->getSectionData(spec.minSectionY() + sy);
                        if (!sd) continue;
                        for (int b = 0; b < 4096; ++b)
                            if (sd->blocks[b] != 0) nonAir++;
                    }
                }

                // Export (pass 0 only)
                if (pass == 0) {
                    for (size_t ci = 0; ci < bCount; ++ci) {
                        size_t gi = bStart + ci;
                        std::vector<uint16_t> blockData(sectionsPerCol * 4096);
                        std::vector<uint16_t> biomeData(sectionsPerCol * 64);
                        for (int32_t sy = 0; sy < sectionsPerCol; ++sy) {
                            SectionData *sd = batchColumns[ci]->getSectionData(spec.minSectionY() + sy);
                            if (sd) {
                                std::memcpy(blockData.data() + sy * 4096,
                                            sd->blocks, 4096 * sizeof(uint16_t));
                                auto &hdr = sd->header;
                                for (int i = 0; i < 64; ++i) {
                                    uint8_t pIdx = hdr.biome_indices[i];
                                    biomeData[sy * 64 + i] =
                                        (pIdx < 16) ? hdr.biome_palette[pIdx] : 0;
                                }
                            }
                        }
                        std::string bp = blockResultsDir + "/chunk_" +
                            std::to_string(allChunks[gi].x) + "_" +
                            std::to_string(allChunks[gi].z) + ".bin";
                        std::ofstream bf(bp, std::ios::binary);
                        if (bf) bf.write(reinterpret_cast<const char*>(blockData.data()),
                                         blockData.size() * sizeof(uint16_t));
                        std::string bmp = biomeResultsDir + "/chunk_" +
                            std::to_string(allChunks[gi].x) + "_" +
                            std::to_string(allChunks[gi].z) + ".bin";
                        std::ofstream bmf(bmp, std::ios::binary);
                        if (bmf) bmf.write(reinterpret_cast<const char*>(biomeData.data()),
                                           biomeData.size() * sizeof(uint16_t));
                    }
                }

                // 释放本批次 ChunkColumn，归还到池（与游戏 unload 一致）
                for (size_t ci = 0; ci < bCount; ++ci) {
                    world.unloadChunk(allChunks[bStart + ci].x,
                                      allChunks[bStart + ci].z);
                }

                chunksProcessed_.store(static_cast<int32_t>(bEnd),
                                       std::memory_order_relaxed);
                auto tNow = std::chrono::high_resolution_clock::now();
                elapsedMs_.store(
                    std::chrono::duration<double, std::milli>(tNow - t0).count(),
                    std::memory_order_relaxed);
            } // end batch loop

            auto tSec1 = std::chrono::high_resolution_clock::now();
            passStats[pass].totalTimeMs =
                std::chrono::duration<double, std::milli>(tSec1 - tSec0).count();
            passStats[pass].sectionsCompleted = totalCompleted;
            passStats[pass].nonAirBlocks = nonAir;

            double passTp = allChunks.size() * 1000.0 /
                            (std::max)(passStats[pass].totalTimeMs, 0.001);
            if (pass == 0)
                pass1Throughput_.store(passTp, std::memory_order_relaxed);
            else
                pass2Throughput_.store(passTp, std::memory_order_relaxed);
        } // end pass loop

        // 使用最后运行的 pass 做统计和 JSON
        int lastPass = passEnd - 1;
        auto &sLast = passStats[lastPass];
        nonAirBlocks_.store(sLast.nonAirBlocks, std::memory_order_relaxed);
        nonAirPercent_.store(
            sLast.nonAirBlocks * 100.0 / (std::max)(totalSections * 4096ULL, 1ULL),
            std::memory_order_relaxed);

        // Performance JSON
        phase_.store(CRUST_PHASE_WRITING_JSON, std::memory_order_relaxed);
        {
            size_t nChunks = allChunks.size();
            std::string jsonPath = benchDir_ + "/performance_stats_scheduler.json";
            std::ofstream jf(jsonPath);
            if (jf) {
                auto &s1 = passStats[0];
                auto &s2 = passStats[1];
                jf << "{\n";
                jf << "  \"testArea\": {\n";
                jf << "    \"centerX\": " << cx << ",\n";
                jf << "    \"centerZ\": " << cz << ",\n";
                jf << "    \"radius\": " << radius << ",\n";
                jf << "    \"totalChunks\": " << nChunks << ",\n";
                jf << "    \"totalSections\": " << sLast.sectionsCompleted << "\n";
                jf << "  },\n";
                // pass1 仅在确实运行了时写入
                if (passStart == 0) {
                    jf << "  \"pass1\": {\n";
                    jf << "    \"description\": \"Output + Statistics\",\n";
                    jf << "    \"totalTimeMs\": " << s1.totalTimeMs << ",\n";
                    jf << "    \"throughputChunks\": "
                       << (nChunks * 1000.0 / (std::max)(s1.totalTimeMs, 0.001)) << ",\n";
                    jf << "    \"throughputSections\": "
                       << (s1.sectionsCompleted * 1000.0 / (std::max)(s1.totalTimeMs, 0.001))
                       << "\n";
                    jf << "  },\n";
                }
                // pass2 仅在确实运行了时写入
                if (passEnd == 2) {
                    jf << "  \"pass2\": {\n";
                    jf << "    \"description\": \"Pure Performance Test\",\n";
                    jf << "    \"totalTimeMs\": " << s2.totalTimeMs << ",\n";
                    jf << "    \"throughputChunks\": "
                       << (nChunks * 1000.0 / (std::max)(s2.totalTimeMs, 0.001)) << ",\n";
                    jf << "    \"throughputSections\": "
                       << (s2.sectionsCompleted * 1000.0 / (std::max)(s2.totalTimeMs, 0.001))
                       << "\n";
                    jf << "  },\n";
                }
                jf << "  \"nonAirBlocks\": " << sLast.nonAirBlocks << ",\n";
                jf << "  \"nonAirBlocksPercent\": "
                   << (sLast.nonAirBlocks * 100.0 / (std::max)(sLast.sectionsCompleted * 4096ULL, 1ULL))
                   << "\n";
                jf << "}\n";
            }
        }

        // 写出任务索引文件 (记录每个 chunk 的数据 bin 与任务 bin 的对应关系)
        if (recordTasks_ && !taskIndex_.empty()) {
            writeTaskIndex();
        }

        // 清理（World 析构自动回收池内存）
        gen.shutdown();
        success = true;
        cleanup();
        status_.store(CRUST_RUNNER_COMPLETE, std::memory_order_release);
    }
};

// ============================================================================
// C API 实现
// ============================================================================

CRUST_API void* crust_runner_create(const char* benchmark_dir) {
    if (!benchmark_dir) return nullptr;
    auto *runner = new (std::nothrow) GpuWorldRunner(benchmark_dir);
    return runner;
}

CRUST_API void crust_runner_destroy(void* runner) {
    if (!runner) return;
    auto *r = static_cast<GpuWorldRunner*>(runner);
    r->stop();
    delete r;
}

CRUST_API int crust_runner_is_valid(void* runner) {
    if (!runner) return 0;
    return static_cast<GpuWorldRunner*>(runner)->isValid() ? 1 : 0;
}

CRUST_API int crust_runner_start(void* runner) {
    if (!runner) return 0;
    return static_cast<GpuWorldRunner*>(runner)->start() ? 1 : 0;
}

CRUST_API void crust_runner_set_mode(void* runner, int mode) {
    if (!runner) return;
    static_cast<GpuWorldRunner*>(runner)->setMode(mode);
}

CRUST_API void crust_runner_set_record_tasks(void* runner, int enable) {
    if (!runner) return;
    static_cast<GpuWorldRunner*>(runner)->setRecordTasks(enable != 0);
}

CRUST_API int crust_runner_get_status(void* runner) {
    if (!runner) return CRUST_RUNNER_ERROR;
    return static_cast<GpuWorldRunner*>(runner)->getStatus();
}

CRUST_API void crust_runner_get_progress(void* runner, CrustRunnerProgress* out) {
    if (!runner || !out) return;
    static_cast<GpuWorldRunner*>(runner)->getProgress(out);
}

CRUST_API const char* crust_runner_get_error(void* runner) {
    if (!runner) return "null runner";
    return static_cast<GpuWorldRunner*>(runner)->getError();
}

#else // !CRUST_USE_VULKAN — Stub 实现

#include "api/gpu_runner_api.h"

CRUST_API void* crust_runner_create(const char*) { return nullptr; }
CRUST_API void crust_runner_destroy(void*) {}
CRUST_API int crust_runner_is_valid(void*) { return 0; }
CRUST_API int crust_runner_start(void*) { return 0; }
CRUST_API void crust_runner_set_mode(void*, int) {}
CRUST_API void crust_runner_set_record_tasks(void*, int) {}
CRUST_API int crust_runner_get_status(void*) { return CRUST_RUNNER_ERROR; }
CRUST_API void crust_runner_get_progress(void*, CrustRunnerProgress*) {}
CRUST_API const char* crust_runner_get_error(void*) { return "GPU not available"; }

#endif // CRUST_USE_VULKAN
