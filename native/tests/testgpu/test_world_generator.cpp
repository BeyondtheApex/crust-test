/**
 * @file test_world_generator.cpp
 * @brief WorldGenerator 端到端集成測試
 *
 * 替代舊 TEST_F(SectionGpuExecutorTest, ExecuteWithRealIRs)。
 * 使用統一 WorldGenerator API，測試完整的世界生成管線：
 *   IR 載入 → WorldGenerator.initialize() → executeSections() → SectionData 驗證
 *
 * 支持:
 * - 預設半徑和配置 (CHUNK_RADIUS, 默認 32)
 * - 基準測試模式 (BENCHMARK_DIR 環境變量)
 * - 雙 Pass (Pass1 輸出 + Pass2 純性能)
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"
#include "gpu/WorldGenerator.h"
#include "memory/SectionData.h"
#include "generator/density_ir.h"
#include "scheduler/ServiceScheduler.h"
#include "scheduler/GpuGenerationService.h"
#include "scheduler/GpuPipelineExecutor.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "Logger.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <vector>



namespace fs = std::filesystem;

namespace crust
{
  namespace gpu
  {
    namespace test
    {

      using namespace generator;

      // ============================================================================
      // 常量
      // ============================================================================

      static const char *DEFAULT_IR_DIR = "../testir/ir_export";
      static const char *TEST_OUTPUT_DIR = "test_output";

      // ============================================================================
      // 輔助結構
      // ============================================================================

      struct BlockStateIdMap
      {
        uint16_t air = 0, stone = 1, deepslate = 2, bedrock = 3;
        uint16_t water = 4, lava = 5;
        uint16_t copperOre = 6, rawCopperBlock = 7, granite = 8;
        uint16_t deepslateIronOre = 9, rawIronBlock = 10, tuff = 11;
        bool loaded = false;
      };

      struct PositionalRandomSeeds
      {
        uint32_t seedLoX = 0, seedLoY = 0, seedHiX = 0, seedHiY = 0;
        bool loaded = false;
      };

      struct BenchmarkConfig
      {
        bool valid = false;
        std::string benchmarkDir;
        int64_t seed = 0;
        int centerX = 0, centerZ = 0, radius = 0, chunkCount = 0;
        BlockStateIdMap blockIds;
        PositionalRandomSeeds aquiferSeeds;
        PositionalRandomSeeds oreSeeds;
      };

      // ============================================================================
      // TestLogger — 全部輸出到文件
      // ============================================================================

      class TestLogger
      {
      public:
        explicit TestLogger(const std::string &path) { file_.open(path, std::ios::trunc); }
        ~TestLogger()
        {
          if (file_.is_open())
            file_.close();
        }

        void log(const std::string &msg)
        {
          if (file_.is_open())
            file_ << msg << '\n';
        }

        template <typename... Args>
        void logf(const char *fmt, Args &&...args)
        {
          char buf[4096];
          if constexpr (sizeof...(args) == 0)
            snprintf(buf, sizeof(buf), "%s", fmt);
          else
            snprintf(buf, sizeof(buf), fmt, std::forward<Args>(args)...);
          log(buf);
        }

        void flush()
        {
          if (file_.is_open())
            file_.flush();
        }
        std::ofstream &stream() { return file_; }

      private:
        std::ofstream file_;
      };

      // ============================================================================
      // Seed 計算
      // ============================================================================

      static uint64_t mixStafford13(uint64_t z)
      {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
      }

      static uint64_t rotl64(uint64_t x, int k)
      {
        return (x << k) | (x >> (64 - k));
      }

      static uint64_t xoroshiroNext(uint64_t &lo, uint64_t &hi)
      {
        uint64_t result = rotl64(lo + hi, 17) + lo;
        hi ^= lo;
        lo = rotl64(lo, 49) ^ hi ^ (hi << 21);
        hi = rotl64(hi, 28);
        return result;
      }

      struct AquiferSeeds
      {
        uint32_t loX, loY, hiX, hiY;
      };

      static AquiferSeeds computeAquiferSeeds(int64_t worldSeed)
      {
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
        if (xLo == 0 && xHi == 0)
        {
          xLo = GOLDEN;
          xHi = SILVER;
        }

        uint64_t r1 = xoroshiroNext(xLo, xHi);
        uint64_t r2 = xoroshiroNext(xLo, xHi);
        return {uint32_t(r1), uint32_t(r1 >> 32), uint32_t(r2), uint32_t(r2 >> 32)};
      }

      // ============================================================================
      // IR 建立工具
      // ============================================================================

      static std::unique_ptr<DensityIR> createConstantDensityIR(double value)
      {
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
      // IR / Config 載入工具
      // ============================================================================

      static std::vector<uint8_t> loadBinaryFile(const std::string &path)
      {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f.is_open())
          return {};
        auto sz = f.tellg();
        f.seekg(0);
        std::vector<uint8_t> buf(sz);
        f.read(reinterpret_cast<char *>(buf.data()), sz);
        return buf;
      }

      static std::unique_ptr<DensityIR> loadDensityIRFromDir(
          const std::string &dir, const std::string &name)
      {
        std::string path = dir + "/" + name + ".bin";
        auto data = loadBinaryFile(path);
        if (data.empty())
          return nullptr;
        return DensityIR::fromBinary(data.data(), data.size());
      }

      static BiomeSearchTree loadBiomeSearchTree(const std::string &path)
      {
        BiomeSearchTree tree;
        auto data = loadBinaryFile(path);
        if (data.empty() || data.size() % sizeof(BiomeEntry) != 0)
          return tree;
        size_t n = data.size() / sizeof(BiomeEntry);
        tree.entries.resize(n);
        std::memcpy(tree.entries.data(), data.data(), data.size());
        return tree;
      }

      /// 簡單 JSON value 解析
      static std::string jsonValue(const std::string &json, const std::string &key)
      {
        std::string sk = "\"" + key + "\":";
        auto pos = json.find(sk);
        if (pos == std::string::npos)
          return "";
        pos += sk.size();
        while (pos < json.size() && json[pos] == ' ')
          pos++;
        if (pos >= json.size())
          return "";
        if (json[pos] == '"')
        {
          auto end = json.find('"', pos + 1);
          return end == std::string::npos ? "" : json.substr(pos + 1, end - pos - 1);
        }
        auto end = pos;
        while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n')
          end++;
        return json.substr(pos, end - pos);
      }

      static int64_t jsonInt64(const std::string &j, const std::string &k)
      {
        auto v = jsonValue(j, k);
        return v.empty() ? 0 : std::stoll(v);
      }
      static int jsonInt(const std::string &j, const std::string &k)
      {
        auto v = jsonValue(j, k);
        return v.empty() ? 0 : std::stoi(v);
      }

      /// 解析 nested JSON section field (e.g. "aquiferSeed" → "seedLoX")
      static int32_t jsonNestedInt(const std::string &json,
                                   const std::string &section, const std::string &field)
      {
        auto sp = json.find("\"" + section + "\":");
        if (sp == std::string::npos)
          return 0;
        auto se = json.find("}", sp);
        if (se == std::string::npos)
          return 0;
        auto sub = json.substr(sp, se - sp);
        auto fk = "\"" + field + "\":";
        auto fp = sub.find(fk);
        if (fp == std::string::npos)
          return 0;
        fp += fk.size();
        while (fp < sub.size() && sub[fp] == ' ')
          fp++;
        bool neg = false;
        if (fp < sub.size() && sub[fp] == '-')
        {
          neg = true;
          fp++;
        }
        auto fe = fp;
        while (fe < sub.size() && std::isdigit(sub[fe]))
          fe++;
        if (fe == fp)
          return 0;
        int64_t val = std::stoll(sub.substr(fp, fe - fp));
        return static_cast<int32_t>(neg ? -val : val);
      }

      /// 解析 blockStateRegistry.json 中的方塊 ID
      static uint16_t parseBlockId(const std::string &json, const std::string &name)
      {
        auto v = jsonValue(json, name);
        return v.empty() ? 0 : static_cast<uint16_t>(std::stoi(v));
      }

      static BenchmarkConfig loadBenchmarkConfig(const std::string &dir)
      {
        BenchmarkConfig cfg;
        cfg.benchmarkDir = dir;

        // metadata.json
        std::ifstream mf(dir + "/metadata.json");
        if (!mf.is_open())
          return cfg;
        std::string meta((std::istreambuf_iterator<char>(mf)), {});
        mf.close();

        cfg.seed = jsonInt64(meta, "seed");
        cfg.centerX = jsonInt(meta, "centerX");
        cfg.centerZ = jsonInt(meta, "centerZ");
        cfg.radius = jsonInt(meta, "radius");
        cfg.chunkCount = jsonInt(meta, "chunkCount");

        // blockStateRegistry.json
        std::ifstream rf(dir + "/ir/blockStateRegistry.json");
        if (rf.is_open())
        {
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
          aq.loaded = reg.find("\"aquiferSeed\":") != std::string::npos && reg.find("\"aquiferSeed\": null") == std::string::npos;

          auto &ore = cfg.oreSeeds;
          ore.seedLoX = uint32_t(jsonNestedInt(reg, "oreSeed", "seedLoX"));
          ore.seedLoY = uint32_t(jsonNestedInt(reg, "oreSeed", "seedLoY"));
          ore.seedHiX = uint32_t(jsonNestedInt(reg, "oreSeed", "seedHiX"));
          ore.seedHiY = uint32_t(jsonNestedInt(reg, "oreSeed", "seedHiY"));
          ore.loaded = reg.find("\"oreSeed\":") != std::string::npos && reg.find("\"oreSeed\": null") == std::string::npos;
        }

        cfg.valid = (cfg.seed != 0 || cfg.chunkCount > 0) && fs::exists(dir + "/ir");
        return cfg;
      }

      // ============================================================================
      // Beardifier 數據載入 (從 benchmark 導出的 beardifier_data/)
      // ============================================================================

      /// Per-chunk Beardifier 二進制數據 (載入自 beardifier_data/chunk_X_Z.bin)
      struct LoadedBeardifierChunk
      {
        int32_t chunkX, chunkZ;
        uint32_t affectedSectionMask;
        std::vector<BeardifierRigid> rigids;
        std::vector<BeardifierJunction> junctions;
      };

      /// 從 beardifier_data/ 目錄載入所有 chunk 的 Beardifier 數據
      static std::unordered_map<int64_t, LoadedBeardifierChunk>
      loadBeardifierData(const std::string &benchDir)
      {
        auto chunkKey = [](int32_t cx, int32_t cz) -> int64_t
        {
          return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cz);
        };

        std::unordered_map<int64_t, LoadedBeardifierChunk> result;
        std::string dataDir = benchDir + "/beardifier_data";
        if (!fs::exists(dataDir))
          return result;

        for (auto &entry : fs::directory_iterator(dataDir))
        {
          if (!entry.is_regular_file() || entry.path().extension() != ".bin")
            continue;
          auto data = loadBinaryFile(entry.path().string());
          if (data.size() < sizeof(BeardifierChunkData))
            continue;

          const auto *hdr = reinterpret_cast<const BeardifierChunkData *>(data.data());
          if (hdr->affectedSectionMask == 0 || (hdr->rigidCount == 0 && hdr->junctionCount == 0))
            continue;

          size_t expectedSize = hdr->getTotalSize();
          if (data.size() < expectedSize)
            continue;

          LoadedBeardifierChunk lbc;
          lbc.chunkX = hdr->chunkX;
          lbc.chunkZ = hdr->chunkZ;
          lbc.affectedSectionMask = hdr->affectedSectionMask;

          const uint8_t *ptr = data.data() + sizeof(BeardifierChunkData);
          lbc.rigids.resize(hdr->rigidCount);
          std::memcpy(lbc.rigids.data(), ptr, hdr->rigidCount * sizeof(BeardifierRigid));
          ptr += hdr->rigidCount * sizeof(BeardifierRigid);

          lbc.junctions.resize(hdr->junctionCount);
          std::memcpy(lbc.junctions.data(), ptr, hdr->junctionCount * sizeof(BeardifierJunction));

          result[chunkKey(lbc.chunkX, lbc.chunkZ)] = std::move(lbc);
        }
        return result;
      }

      // ============================================================================
      // VE IR 載入 (WorldGeneratorIRType 0~9)
      // ============================================================================

      struct VEIRSet
      {
        std::array<std::unique_ptr<DensityIR>, VE_IR_COUNT> irs;

        void getPointers(const DensityIR *ptrs[VE_IR_COUNT]) const
        {
          for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
            ptrs[i] = irs[i].get();
        }
      };

      static VEIRSet loadRealVEIRs(const std::string &dir)
      {
        VEIRSet set;
        set.irs[0] = loadDensityIRFromDir(dir, "temperature");
        set.irs[1] = loadDensityIRFromDir(dir, "vegetation");
        set.irs[2] = loadDensityIRFromDir(dir, "continents");
        set.irs[3] = loadDensityIRFromDir(dir, "erosion");
        set.irs[4] = loadDensityIRFromDir(dir, "ridges");
        set.irs[5] = createConstantDensityIR(0.0); // shift_x
        set.irs[6] = createConstantDensityIR(0.0); // shift_z
        set.irs[7] = loadDensityIRFromDir(dir, "preliminarySurfaceLevel");
        if (!set.irs[7])
          set.irs[7] = loadDensityIRFromDir(dir, "offset");
        set.irs[8] = loadDensityIRFromDir(dir, "lavaNoise");
        if (!set.irs[8])
          set.irs[8] = createConstantDensityIR(0.0);
        set.irs[9] = loadDensityIRFromDir(dir, "fluidLevelFloodednessNoise");
        if (!set.irs[9])
          set.irs[9] = createConstantDensityIR(0.0);
        return set;
      }

      // ============================================================================
      // Test Fixture
      // ============================================================================

      class WorldGeneratorTest : public ::testing::Test
      {
      protected:
        bool gpuAvailable = false;
        bool useBenchmark = false;
        std::string irDir;
        std::string outputDir;
        BenchmarkConfig benchCfg;
        std::unique_ptr<TestLogger> log;

        void SetUp() override
        {
          // GPU 初始化
          gpuAvailable = (initializeGpuSystem() == GpuResult::Success);
          if (!gpuAvailable)
          {
            log = std::make_unique<TestLogger>("test_output/world_generator_test.log");
            return;
          }

          // IR 目錄
          const char *benchDir = std::getenv("BENCHMARK_DIR");
          if (benchDir && fs::exists(std::string(benchDir) + "/ir"))
          {
            benchCfg = loadBenchmarkConfig(benchDir);
            useBenchmark = benchCfg.valid;
            irDir = std::string(benchDir) + "/ir";
          }
          if (irDir.empty())
          {
            // 嘗試多個可能的路徑 (與 test_section_gpu_executor 對齊)
            for (const char *p : {
                     DEFAULT_IR_DIR, // ../testir/ir_export
                     "testir/ir_export",
                     "../ir_export",
                     "../../testir/ir_export",
                     "../../../testir/ir_export",
                     "../../tests/testir/ir_export",
                     "../tests/testir/ir_export",
                     "tests/testir/ir_export",
                 })
            {
              if (fs::exists(p))
              {
                irDir = p;
                break;
              }
            }
          }

          // 輸出目錄 + 日誌
          const char *testName = ::testing::UnitTest::GetInstance()->current_test_info()->name();
          if (useBenchmark)
          {
            outputDir = benchCfg.benchmarkDir;
            log = std::make_unique<TestLogger>(outputDir + "/gpu_test_" + testName + ".log");
          }
          else
          {
            outputDir = TEST_OUTPUT_DIR;
            log = std::make_unique<TestLogger>(outputDir + "/" + testName + ".log");
          }
          fs::create_directories(outputDir);

          log->logf("GPU: %s | Benchmark: %s | IR dir: %s",
                    gpuAvailable ? "OK" : "NO",
                    useBenchmark ? "YES" : "NO",
                    irDir.empty() ? "(none)" : irDir.c_str());
        }

        void TearDown() override
        {
          shutdownGpuSystem();
        }

        /// 載入所有非 VE 的 IR (density, aquifer, ore, climate)
        struct ExtraIRs
        {
          std::unique_ptr<DensityIR> finalDensity;
          std::unique_ptr<DensityIR> barrierNoise, floodedness, fluidSpread, lavaNoise;
          std::unique_ptr<DensityIR> veinToggle, veinRidged, veinGap;
          std::unique_ptr<DensityIR> depth;
          bool hasAquifer() const { return barrierNoise && floodedness && fluidSpread && lavaNoise; }
          bool hasOreVein() const { return veinToggle && veinRidged && veinGap; }
        };

        ExtraIRs loadExtraIRs()
        {
          ExtraIRs e;
          e.finalDensity = loadDensityIRFromDir(irDir, "finalDensity");
          e.barrierNoise = loadDensityIRFromDir(irDir, "barrierNoise");
          e.floodedness = loadDensityIRFromDir(irDir, "fluidLevelFloodednessNoise");
          e.fluidSpread = loadDensityIRFromDir(irDir, "fluidLevelSpreadNoise");
          e.lavaNoise = loadDensityIRFromDir(irDir, "lavaNoise");
          e.veinToggle = loadDensityIRFromDir(irDir, "veinToggle");
          e.veinRidged = loadDensityIRFromDir(irDir, "veinRidged");
          e.veinGap = loadDensityIRFromDir(irDir, "veinGap");
          e.depth = loadDensityIRFromDir(irDir, "depth");
          return e;
        }

        /// 以 SectionData 佈局分配對齊記憶體 (12416 B / section)
        struct AlignedDeleter
        {
          void operator()(SectionData *p) const
          {
            if (p)
            {
              p->~SectionData();
#ifdef _WIN32
              _aligned_free(p);
#else
              std::free(p);
#endif
            }
          }
        };
        using SectionPtr = std::unique_ptr<SectionData, AlignedDeleter>;

        static SectionPtr allocSection()
        {
          void *mem = nullptr;
#ifdef _WIN32
          mem = _aligned_malloc(sizeof(SectionData), 128);
#else
          if (posix_memalign(&mem, 128, sizeof(SectionData)) != 0)
            mem = nullptr;
#endif
          if (!mem)
            return nullptr;
          auto *sd = new (mem) SectionData();
          sd->initEmpty();
          return SectionPtr(sd);
        }
      };

      // ============================================================================
      // TEST_F: ExecuteWithRealIRs (WorldGenerator 版)
      // ============================================================================

      TEST_F(WorldGeneratorTest, NewExecuteWithRealIRs)
      {
        if (!gpuAvailable)
          GTEST_SKIP() << "GPU not available";
        if (irDir.empty())
          GTEST_SKIP() << "IR export directory not found";

        // ====== 參數 ======
        const int64_t worldSeed = useBenchmark ? benchCfg.seed : 12345;
        const int32_t cx = useBenchmark ? benchCfg.centerX : 0;
        const int32_t cz = useBenchmark ? benchCfg.centerZ : 0;
        const int32_t radius = (useBenchmark && benchCfg.radius > 0) ? benchCfg.radius : 32;

        log->logf("Mode: %s | seed=%lld center=(%d,%d) radius=%d",
                  useBenchmark ? "BENCHMARK" : "DEFAULT", worldSeed, cx, cz, radius);

        // ====== Step 1: 載入所有 IR ======
        log->log("[Step 1] Loading IRs...");
        VEIRSet veSet = loadRealVEIRs(irDir);
        ExtraIRs extra = loadExtraIRs();
        ASSERT_NE(extra.finalDensity, nullptr) << "Failed to load finalDensity IR";

        // BiomeSearchTree
        auto biomeTree = loadBiomeSearchTree(irDir + "/biomeSearchTree.bin");
        log->logf("  finalDensity: %zu nodes | aquifer:%s oreVein:%s biome:%zu depth:%s",
                  extra.finalDensity->nodes.size(),
                  extra.hasAquifer() ? "Y" : "N",
                  extra.hasOreVein() ? "Y" : "N",
                  biomeTree.entries.size(),
                  extra.depth ? "Y" : "N");

        // ====== Step 2: 配置 WorldGenerator ======
        log->log("[Step 2] Configuring WorldGenerator...");
        WorldGenerator gen;

        // Config
        WorldgenPipelineSpec spec{};
        spec.minY = -64;
        spec.maxY = 320;
        spec.height = 384;
        spec.seaLevel = 63;
        spec.lavaLevel = -54;
        spec.noiseSizeHorizontal = 1;
        spec.noiseSizeVertical = 2;
        spec.worldSeed = worldSeed;
        spec.options.enableAquifer = true;
        spec.options.enableOreVein = true;
        spec.options.enableBiomeOutput = true;
        spec.options.enableBlockGeneration = true;
        spec.maxColumnsPerBatch = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
        spec.maxColumnsPerCall = spec.maxColumnsPerBatch;
        spec.regionPoolCapacity = spec.maxColumnsPerBatch * 6; // 最壞情況: 每 chunk 依賴 6 個 region
        spec.veBatchSize = 16;

        // Aquifer/Ore seeds
        if (useBenchmark && benchCfg.aquiferSeeds.loaded)
        {
          spec.aquiferSeeds = {benchCfg.aquiferSeeds.seedLoX, benchCfg.aquiferSeeds.seedLoY,
                               benchCfg.aquiferSeeds.seedHiX, benchCfg.aquiferSeeds.seedHiY};
        }
        else
        {
          auto as = computeAquiferSeeds(worldSeed);
          spec.aquiferSeeds = {as.loX, as.loY, as.hiX, as.hiY};
        }
        if (useBenchmark && benchCfg.oreSeeds.loaded)
        {
          spec.oreVeinSeeds = {benchCfg.oreSeeds.seedLoX, benchCfg.oreSeeds.seedLoY,
                               benchCfg.oreSeeds.seedHiX, benchCfg.oreSeeds.seedHiY};
        }
        WorldgenInitDesc initDesc;
        initDesc.spec = spec;

        // Block IDs
        WorldGeneratorBlockIds blk{};
        if (useBenchmark && benchCfg.blockIds.loaded)
        {
          blk.air = benchCfg.blockIds.air;
          blk.stone = benchCfg.blockIds.stone;
          blk.bedrock = benchCfg.blockIds.bedrock;
          blk.water = benchCfg.blockIds.water;
          blk.lava = benchCfg.blockIds.lava;
          blk.copperOre = benchCfg.blockIds.copperOre;
          blk.rawCopperBlock = benchCfg.blockIds.rawCopperBlock;
          blk.granite = benchCfg.blockIds.granite;
          blk.deepslateIronOre = benchCfg.blockIds.deepslateIronOre;
          blk.rawIronBlock = benchCfg.blockIds.rawIronBlock;
          blk.tuff = benchCfg.blockIds.tuff;
        }
        else
        {
          blk = {0, 1, 2, 3, 4, 5, 0, 0, 0, 0, 0, 0};
        }
        initDesc.blockIds = blk;

        // IRs
        const DensityIR *veIRs[VE_IR_COUNT];
        veSet.getPointers(veIRs);
        for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
          initDesc.irs[i] = veIRs[i];
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::FinalDensity)] = extra.finalDensity.get();
        if (extra.depth)
          initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::Depth)] = extra.depth.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::BarrierNoise)] = extra.barrierNoise.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::Floodedness)] = extra.floodedness.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::FluidSpread)] = extra.fluidSpread.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::LavaNoise)] = extra.lavaNoise.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinToggle)] = extra.veinToggle.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinRidged)] = extra.veinRidged.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinGap)] = extra.veinGap.get();
        initDesc.biomeSearchTree = std::move(biomeTree);

        // Initialize
        log->log("[Step 2.5] Initializing WorldGenerator...");
        GpuResult initResult = gen.initialize(std::move(initDesc));
        ASSERT_EQ(initResult, GpuResult::Success) << "WorldGenerator initialize failed";
        log->log("  WorldGenerator initialized OK");

        // 初始化三重緩衝 (用於 executeSectionsPipelined 流水線模式)
        const bool usePipelined = true; // 啟用三重緩衝流水線
        if (usePipelined)
        {
          bool tbOk = gen.initTripleBuffering();
          ASSERT_TRUE(tbOk) << "initTripleBuffering failed";
          log->log("  Triple buffering initialized (3 frames in flight)");
        }

        // ====== Step 3: 生成 Chunk 列表 (正方形) ======
        log->log("[Step 3] Generating chunk list...");
        struct ChunkPos
        {
          int32_t x, z;
        };
        std::vector<ChunkPos> allChunks;
        const int32_t side = 2 * radius + 1;
        allChunks.reserve(size_t(side) * side);
        for (int32_t dx = -radius; dx <= radius; ++dx)
          for (int32_t dz = -radius; dz <= radius; ++dz)
            allChunks.push_back({cx + dx, cz + dz});
        log->logf("  %zu chunks (%d×%d)", allChunks.size(), side, side);

        // ====== Step 4: 分配固定批次緩衝 (流式處理) ======
        const int32_t sectionsPerCol = spec.sectionsPerColumn(); // 24
        const size_t totalSections = allChunks.size() * sectionsPerCol;
        const size_t batchChunks = spec.maxColumnsPerBatch; // 64
        const size_t sectionsPerBatch = batchChunks * sectionsPerCol;
        log->logf("[Step 4] Streaming: %zu chunks in batches of %zu (buffer ~%.1f MB, total ~%.1f GB)",
                  allChunks.size(), batchChunks,
                  sectionsPerBatch * 12416.0 / (1024.0 * 1024.0),
                  totalSections * 12416.0 / (1024.0 * 1024.0 * 1024.0));

        std::vector<SectionPtr> batchStorage;
        batchStorage.reserve(sectionsPerBatch);
        for (size_t i = 0; i < sectionsPerBatch; ++i)
          batchStorage.push_back(allocSection());

        // ====== Step 5: 分階段執行 (VE → Section, 分別計時) ======
        struct StageStats
        {
          double veTimeMs = 0;
          double sectionTimeMs = 0;
          double totalTimeMs = 0;
          size_t regionsComputed = 0;
          size_t sectionsCompleted = 0;
          uint64_t nonAirBlocks = 0;
        };
        StageStats stats[2];

        // Benchmark 輸出目錄
        std::string blockResultsDir, biomeResultsDir;
        if (useBenchmark)
        {
          blockResultsDir = outputDir + "/gpu_block_results";
          biomeResultsDir = outputDir + "/gpu_biome_results";
          fs::create_directories(blockResultsDir);
          fs::create_directories(biomeResultsDir);
        }

        for (int pass = 0; pass < 2; ++pass)
        {
          log->logf("[Step 5] Pass %d: %s", pass + 1,
                    pass == 0 ? "Output + Statistics" : "Pure Performance");

          // --- VE 階段: 預計算所有 Region ---
          // 收集需要的 Region
          std::unordered_set<int64_t> uniqueRegions;
          auto regionKey = [](int32_t rx, int32_t rz) -> int64_t
          {
            return (int64_t(rx) << 32) | uint32_t(rz);
          };
          for (auto &ch : allChunks)
          {
            int32_t rx = ch.x >> 2;
            int32_t rz = ch.z >> 2;
            for (int dx = -1; dx <= 1; ++dx)
              for (int dz = -1; dz <= 1; ++dz)
                uniqueRegions.insert(regionKey(rx + dx, rz + dz));
          }

          std::vector<WorldGenerator::VERegionRequest> veReqs;
          veReqs.reserve(uniqueRegions.size());
          for (int64_t k : uniqueRegions)
          {
            WorldGenerator::VERegionRequest r;
            r.regionX = int32_t(k >> 32);
            r.regionZ = int32_t(k & 0xFFFFFFFF);
            r.slotIndex = 0;
            veReqs.push_back(r);
          }

          auto tVE0 = std::chrono::high_resolution_clock::now();
          size_t veOk = gen.executeVE(veReqs);
          gen.waitVEIdle();
          auto tVE1 = std::chrono::high_resolution_clock::now();
          stats[pass].veTimeMs = std::chrono::duration<double, std::milli>(tVE1 - tVE0).count();
          stats[pass].regionsComputed = veOk;

          // --- Section 階段 (流式批次) ---
          auto tSec0 = std::chrono::high_resolution_clock::now();
          size_t totalCompleted = 0;
          uint64_t nonAir = 0;

          for (size_t bStart = 0; bStart < allChunks.size(); bStart += batchChunks)
          {
            size_t bEnd = std::min(bStart + batchChunks, allChunks.size());
            size_t bCount = bEnd - bStart;

            // Clear batch buffer for reuse
            for (size_t i = 0; i < bCount * sectionsPerCol; ++i)
            {
              batchStorage[i]->initEmpty();
              std::memset(batchStorage[i]->blocks, 0, sizeof(batchStorage[i]->blocks));
            }

            // Build requests for this batch
            std::vector<WorldGenerator::SectionRequest> batchReqs;
            batchReqs.reserve(bCount * sectionsPerCol);
            for (size_t ci = 0; ci < bCount; ++ci)
            {
              for (int32_t sy = 0; sy < sectionsPerCol; ++sy)
              {
                size_t idx = ci * sectionsPerCol + sy;
                auto &sd = *batchStorage[idx];
                WorldGenerator::SectionRequest sr{};
                sr.chunkX = allChunks[bStart + ci].x;
                sr.chunkZ = allChunks[bStart + ci].z;
                sr.sectionY = spec.minSectionY() + sy;
                sr.outputBlocks = sd.blocks;
                sr.outputBiomes = nullptr;
                sr.outputHeader = &sd.header;
                batchReqs.push_back(sr);
              }
            }

            // Execute batch
            size_t completed = usePipelined
                                   ? gen.executeSectionsPipelined(batchReqs)
                                   : gen.executeSections(batchReqs);
            totalCompleted += completed;

            // Count non-air blocks
            for (size_t i = 0; i < bCount * sectionsPerCol; ++i)
              for (int b = 0; b < 4096; ++b)
                if (batchStorage[i]->blocks[b] != 0)
                  nonAir++;

            // Export (pass 0 + benchmark only)
            if (pass == 0 && useBenchmark && !blockResultsDir.empty())
            {
              for (size_t ci = 0; ci < bCount; ++ci)
              {
                size_t globalCi = bStart + ci;
                std::vector<uint16_t> chunkBlockData(sectionsPerCol * 4096);
                for (int32_t sy = 0; sy < sectionsPerCol; ++sy)
                {
                  size_t idx = ci * sectionsPerCol + sy;
                  std::memcpy(chunkBlockData.data() + sy * 4096,
                              batchStorage[idx]->blocks, 4096 * sizeof(uint16_t));
                }
                std::string blockPath = blockResultsDir + "/chunk_" +
                                        std::to_string(allChunks[globalCi].x) + "_" +
                                        std::to_string(allChunks[globalCi].z) + ".bin";
                std::ofstream blockFile(blockPath, std::ios::binary);
                if (blockFile)
                  blockFile.write(reinterpret_cast<const char *>(chunkBlockData.data()),
                                  chunkBlockData.size() * sizeof(uint16_t));

                std::vector<uint16_t> biomeIds(sectionsPerCol * 64);
                for (int32_t sy = 0; sy < sectionsPerCol; ++sy)
                {
                  size_t idx = ci * sectionsPerCol + sy;
                  auto &hdr = batchStorage[idx]->header;
                  for (int i = 0; i < 64; ++i)
                  {
                    uint8_t pIdx = hdr.biome_indices[i];
                    biomeIds[sy * 64 + i] = (pIdx < 16) ? hdr.biome_palette[pIdx] : 0;
                  }
                }
                std::string biomePath = biomeResultsDir + "/chunk_" +
                                        std::to_string(allChunks[globalCi].x) + "_" +
                                        std::to_string(allChunks[globalCi].z) + ".bin";
                std::ofstream biomeFile(biomePath, std::ios::binary);
                if (biomeFile)
                  biomeFile.write(reinterpret_cast<const char *>(biomeIds.data()),
                                  biomeIds.size() * sizeof(uint16_t));
              }
            }
          } // end batch loop

          auto tSec1 = std::chrono::high_resolution_clock::now();
          stats[pass].sectionTimeMs = std::chrono::duration<double, std::milli>(tSec1 - tSec0).count();
          stats[pass].totalTimeMs = stats[pass].veTimeMs + stats[pass].sectionTimeMs;
          stats[pass].sectionsCompleted = totalCompleted;
          stats[pass].nonAirBlocks = nonAir;

          log->logf("  VE: %zu regions in %.1f ms (%.0f reg/s)",
                    veOk, stats[pass].veTimeMs,
                    veOk * 1000.0 / std::max(stats[pass].veTimeMs, 0.001));
          log->logf("  Section: %zu/%zu sections in %.1f ms (%.0f chunks/s, %.0f sec/s)",
                    totalCompleted, totalSections, stats[pass].sectionTimeMs,
                    (totalCompleted / sectionsPerCol) * 1000.0 / std::max(stats[pass].sectionTimeMs, 0.001),
                    totalCompleted * 1000.0 / std::max(stats[pass].sectionTimeMs, 0.001));
          if (pass == 0 && useBenchmark)
            log->logf("  Exported %zu chunks to %s", allChunks.size(), blockResultsDir.c_str());
        }

        // ====== Step 6: 性能統計 (與舊測試相同格式) ======
        // 計算吞吐量
        auto computeThroughput = [](const StageStats &s, size_t nChunks, size_t nRegions)
        {
          struct
          {
            double veTpReg, veTpChk, secTpChk, secTpSec;
          } tp{};
          tp.veTpReg = nRegions * 1000.0 / std::max(s.veTimeMs, 0.001);
          tp.veTpChk = nRegions * 16.0 * 1000.0 / std::max(s.veTimeMs, 0.001);
          tp.secTpChk = nChunks * 1000.0 / std::max(s.sectionTimeMs, 0.001);
          tp.secTpSec = s.sectionsCompleted * 1000.0 / std::max(s.sectionTimeMs, 0.001);
          return tp;
        };

        auto &s2 = stats[1]; // Pass 2 = Pure Performance
        size_t nChunks = s2.sectionsCompleted / sectionsPerCol;
        auto tp2 = computeThroughput(s2, nChunks, s2.regionsComputed);

        log->log("");
        log->log("========================================");
        log->log("PERFORMANCE STATISTICS (Pass 2 - Pure Performance)");
        log->log("========================================");

        log->logf("Test Area: radius %d chunks (diameter %d)", radius, radius * 2);
        log->logf("Total Chunks: %zu", allChunks.size());
        log->logf("Total Regions: %zu", s2.regionsComputed);
        log->logf("Total Sections: %zu", s2.sectionsCompleted);

        log->log("");
        log->log("VE Stage:");
        log->logf("  Time: %.1f ms", s2.veTimeMs);
        log->logf("  Throughput: %.1f regions/sec", tp2.veTpReg);
        log->logf("  Throughput: %.1f chunks/sec", tp2.veTpChk);

        log->log("");
        log->log("Section Stage:");
        log->logf("  Time: %.1f ms", s2.sectionTimeMs);
        log->logf("  Throughput: %.1f chunks/sec", tp2.secTpChk);
        log->logf("  Throughput: %.1f sections/sec", tp2.secTpSec);

        log->log("");
        log->log("Total Pipeline:");
        log->logf("  Time: %.1f ms", s2.totalTimeMs);
        log->logf("  Throughput: %.1f chunks/sec",
                  allChunks.size() * 1000.0 / std::max(s2.totalTimeMs, 0.001));
        log->logf("  Non-air blocks: %llu (%.1f%%)",
                  s2.nonAirBlocks,
                  s2.nonAirBlocks * 100.0 / std::max(s2.sectionsCompleted * 4096ULL, 1ULL));

        // 輸出 JSON 格式性能統計 (benchmark 模式)
        if (useBenchmark)
        {
          auto &s1 = stats[0];
          auto tp1 = computeThroughput(s1, s1.sectionsCompleted / sectionsPerCol, s1.regionsComputed);

          std::string jsonPath = outputDir + "/performance_stats.json";
          std::ofstream jsonFile(jsonPath);
          if (jsonFile)
          {
            jsonFile << "{\n";
            jsonFile << "  \"testArea\": {\n";
            jsonFile << "    \"centerX\": " << cx << ",\n";
            jsonFile << "    \"centerZ\": " << cz << ",\n";
            jsonFile << "    \"radius\": " << radius << ",\n";
            jsonFile << "    \"totalChunks\": " << allChunks.size() << ",\n";
            jsonFile << "    \"totalRegions\": " << s2.regionsComputed << ",\n";
            jsonFile << "    \"totalSections\": " << s2.sectionsCompleted << "\n";
            jsonFile << "  },\n";
            jsonFile << "  \"pass1\": {\n";
            jsonFile << "    \"description\": \"Output + Statistics\",\n";
            jsonFile << "    \"veTimeMs\": " << s1.veTimeMs << ",\n";
            jsonFile << "    \"sectionTimeMs\": " << s1.sectionTimeMs << ",\n";
            jsonFile << "    \"totalTimeMs\": " << s1.totalTimeMs << ",\n";
            jsonFile << "    \"veThroughputRegions\": " << tp1.veTpReg << ",\n";
            jsonFile << "    \"veThroughputChunks\": " << tp1.veTpChk << ",\n";
            jsonFile << "    \"sectionThroughputChunks\": " << tp1.secTpChk << ",\n";
            jsonFile << "    \"sectionThroughputSections\": " << tp1.secTpSec << "\n";
            jsonFile << "  },\n";
            jsonFile << "  \"pass2\": {\n";
            jsonFile << "    \"description\": \"Pure Performance Test\",\n";
            jsonFile << "    \"veTimeMs\": " << s2.veTimeMs << ",\n";
            jsonFile << "    \"sectionTimeMs\": " << s2.sectionTimeMs << ",\n";
            jsonFile << "    \"totalTimeMs\": " << s2.totalTimeMs << ",\n";
            jsonFile << "    \"veThroughputRegions\": " << tp2.veTpReg << ",\n";
            jsonFile << "    \"veThroughputChunks\": " << tp2.veTpChk << ",\n";
            jsonFile << "    \"sectionThroughputChunks\": " << tp2.secTpChk << ",\n";
            jsonFile << "    \"sectionThroughputSections\": " << tp2.secTpSec << "\n";
            jsonFile << "  },\n";
            jsonFile << "  \"nonAirBlocks\": " << s2.nonAirBlocks << ",\n";
            jsonFile << "  \"nonAirBlocksPercent\": "
                     << (s2.nonAirBlocks * 100.0 / std::max(s2.sectionsCompleted * 4096ULL, 1ULL)) << "\n";
            jsonFile << "}\n";
            log->logf("Performance stats exported to: %s", jsonPath.c_str());
          }
        }

        // 基本斷言
        EXPECT_GT(stats[0].nonAirBlocks, 0u) << "No non-air blocks generated";
        EXPECT_EQ(stats[0].sectionsCompleted, totalSections) << "Not all sections completed";

        // 清理
        gen.shutdown();
        log->log("WorldGenerator test COMPLETED");
      }

      // ============================================================================
      // TEST_F: SchedulerIntegration — 3-Thread Pipeline + ChunkColumn Pool
      //
      // 使用 GpuPipelineExecutor 三線程流水線 (Prep/GPU/Readback)
      // 模擬遊戲真實流程:
      //   World.getOrCreateColumn → RingBuffer → Pipeline Executor → 讀回 → unloadChunk
      // ChunkColumn 使用分頁池管理，批次處理後立即釋放，記憶體可重用。
      // ============================================================================

      /// 測試專用 IService: 讀 ring buffer, 建構 SectionRequest, 呼叫 WorldGenerator
      class TestGenService : public scheduler::IService
      {
      public:
        TestGenService(WorldGenerator *gen,
                       std::unique_ptr<scheduler::GpuGenRequestRing> ring,
                       std::vector<SectionData *> sectionDataPtrs,
                       int32_t sectionsPerCol)
            : gen_(gen), ring_(std::move(ring)), sectionPtrs_(std::move(sectionDataPtrs)), sectionsPerCol_(sectionsPerCol), minSY_(gen->getPipelineSpec().minSectionY())
        {
          reqBuf_.resize(SectionBatchLimits::MAX_COLUMNS_PER_BATCH);
        }

        const char *name() const override { return "TestGen"; }
        void onStart() override {}
        void onStop() override {}
        bool hasWork() const override { return ring_ && ring_->hasPending(); }

        void onTick(float) override
        {
          using namespace scheduler;
          if (!gen_ || !ring_ || !ring_->isActive())
            return;
          if (!gen_->isInitialized())
            return;

          size_t count = ring_->peekBatch(reqBuf_.data(), reqBuf_.size());
          if (count == 0)
            return;

          std::vector<WorldGenerator::SectionRequest> srs;
          srs.reserve(count * 24);

          for (size_t i = 0; i < count; ++i)
          {
            auto *req = reqBuf_[i];
            req->status = scheduler::GPU_GEN_STATUS_PROCESSING;

            // columnAddr 在本測試中是 sectionPtrs_ 陣列中的 chunk index
            size_t chunkIdx = static_cast<size_t>(req->columnAddr);
            for (int32_t s = 0; s < sectionsPerCol_ && s < 24; ++s)
            {
              if (!(req->sectionMask & (1u << s)))
                continue;
              size_t sdIdx = chunkIdx * sectionsPerCol_ + s;
              if (sdIdx >= sectionPtrs_.size())
                continue;
              SectionData *sd = sectionPtrs_[sdIdx];
              WorldGenerator::SectionRequest sr{};
              sr.chunkX = req->chunkX;
              sr.chunkZ = req->chunkZ;
              sr.sectionY = minSY_ + s;
              sr.outputBlocks = sd->blocks;
              sr.outputBiomes = nullptr;
              sr.outputHeader = &sd->header;
              srs.push_back(sr);
            }
          }

          if (!srs.empty())
          {
            size_t done = gen_->executeSectionsPipelined(srs);
            totalSections_.fetch_add(done, std::memory_order_relaxed);
          }

          for (size_t i = 0; i < count; ++i)
          {
            if (reqBuf_[i]->status == scheduler::GPU_GEN_STATUS_PROCESSING)
              reqBuf_[i]->status = scheduler::GPU_GEN_STATUS_COMPLETE;
          }
          ring_->advanceRead(uint32_t(count));
          totalRequests_.fetch_add(count, std::memory_order_relaxed);
        }

        uint64_t getTotalRequests() const { return totalRequests_.load(); }
        uint64_t getTotalSections() const { return totalSections_.load(); }
        scheduler::GpuGenRequestRing *getRing() { return ring_.get(); }

      private:
        WorldGenerator *gen_;
        std::unique_ptr<scheduler::GpuGenRequestRing> ring_;
        std::vector<SectionData *> sectionPtrs_;
        int32_t sectionsPerCol_;
        int32_t minSY_;
        std::vector<scheduler::GpuGenRequest *> reqBuf_;
        std::atomic<uint64_t> totalRequests_{0};
        std::atomic<uint64_t> totalSections_{0};
      };

      TEST_F(WorldGeneratorTest, SchedulerIntegration)
      {
        if (!gpuAvailable)
          GTEST_SKIP() << "GPU not available";
        if (irDir.empty())
          GTEST_SKIP() << "IR export directory not found";

        using namespace scheduler;

        // ====== 參數 ======
        const int64_t worldSeed = useBenchmark ? benchCfg.seed : 12345;
        const int32_t cx = useBenchmark ? benchCfg.centerX : 0;
        const int32_t cz = useBenchmark ? benchCfg.centerZ : 0;
        const int32_t radius = (useBenchmark && benchCfg.radius > 0) ? benchCfg.radius : 8;

        log->logf("Mode: %s | seed=%lld center=(%d,%d) radius=%d",
                  useBenchmark ? "BENCHMARK" : "DEFAULT", worldSeed, cx, cz, radius);

        // ====== Step 1: 載入 IR ======
        log->log("[Step 1] Loading IRs...");
        VEIRSet veSet = loadRealVEIRs(irDir);
        ExtraIRs extra = loadExtraIRs();
        ASSERT_NE(extra.finalDensity, nullptr) << "Failed to load finalDensity IR";
        auto biomeTree = loadBiomeSearchTree(irDir + "/biomeSearchTree.bin");

        // ====== Step 2: 配置 WorldGenerator ======
        log->log("[Step 2] Configuring WorldGenerator...");
        WorldGenerator gen;

        WorldgenPipelineSpec spec{};
        spec.minY = -64;
        spec.maxY = 320;
        spec.height = 384;
        spec.seaLevel = 63;
        spec.lavaLevel = -54;
        spec.noiseSizeHorizontal = 1;
        spec.noiseSizeVertical = 2;
        spec.worldSeed = worldSeed;
        spec.options.enableAquifer = true;
        spec.options.enableOreVein = true;
        spec.options.enableBiomeOutput = true;
        spec.options.enableBlockGeneration = true;
        spec.maxColumnsPerBatch = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
        spec.maxColumnsPerCall = spec.maxColumnsPerBatch;
        spec.regionPoolCapacity = spec.maxColumnsPerBatch * 6; // 最壞情況: 每 chunk 依賴 6 個 region
        spec.veBatchSize = 16;

        if (useBenchmark && benchCfg.aquiferSeeds.loaded)
          spec.aquiferSeeds = {benchCfg.aquiferSeeds.seedLoX, benchCfg.aquiferSeeds.seedLoY,
                               benchCfg.aquiferSeeds.seedHiX, benchCfg.aquiferSeeds.seedHiY};
        else
        {
          auto as = computeAquiferSeeds(worldSeed);
          spec.aquiferSeeds = {as.loX, as.loY, as.hiX, as.hiY};
        }
        if (useBenchmark && benchCfg.oreSeeds.loaded)
          spec.oreVeinSeeds = {benchCfg.oreSeeds.seedLoX, benchCfg.oreSeeds.seedLoY,
                               benchCfg.oreSeeds.seedHiX, benchCfg.oreSeeds.seedHiY};
        WorldgenInitDesc initDesc;
        initDesc.spec = spec;

        WorldGeneratorBlockIds blk{};
        if (useBenchmark && benchCfg.blockIds.loaded)
        {
          blk.air = benchCfg.blockIds.air;
          blk.stone = benchCfg.blockIds.stone;
          blk.bedrock = benchCfg.blockIds.bedrock;
          blk.water = benchCfg.blockIds.water;
          blk.lava = benchCfg.blockIds.lava;
          blk.copperOre = benchCfg.blockIds.copperOre;
          blk.rawCopperBlock = benchCfg.blockIds.rawCopperBlock;
          blk.granite = benchCfg.blockIds.granite;
          blk.deepslateIronOre = benchCfg.blockIds.deepslateIronOre;
          blk.rawIronBlock = benchCfg.blockIds.rawIronBlock;
          blk.tuff = benchCfg.blockIds.tuff;
        }
        else
        {
          blk = {0, 1, 2, 3, 4, 5, 0, 0, 0, 0, 0, 0};
        }
        initDesc.blockIds = blk;

        const DensityIR *veIRs[VE_IR_COUNT];
        veSet.getPointers(veIRs);
        for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
          initDesc.irs[i] = veIRs[i];
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::FinalDensity)] = extra.finalDensity.get();
        if (extra.depth)
          initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::Depth)] = extra.depth.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::BarrierNoise)] = extra.barrierNoise.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::Floodedness)] = extra.floodedness.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::FluidSpread)] = extra.fluidSpread.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::LavaNoise)] = extra.lavaNoise.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinToggle)] = extra.veinToggle.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinRidged)] = extra.veinRidged.get();
        initDesc.irs[static_cast<size_t>(WorldGeneratorIRType::VeinGap)] = extra.veinGap.get();
        initDesc.biomeSearchTree = std::move(biomeTree);

        log->log("[Step 2.5] Initializing WorldGenerator...");
        ASSERT_EQ(gen.initialize(std::move(initDesc)), GpuResult::Success) << "WorldGenerator init failed";
        log->log("  WorldGenerator initialized OK");

        // 初始化三重緩衝 (用於 executeSectionsPipelined 流水線模式)
        {
          bool tbOk = gen.initTripleBuffering();
          ASSERT_TRUE(tbOk) << "initTripleBuffering failed";
          log->log("  Triple buffering initialized (3 frames in flight)");
        }

        // ====== Step 3: Chunk 列表 ======
        struct ChunkPos
        {
          int32_t x, z;
        };
        std::vector<ChunkPos> allChunks;
        const int32_t side = 2 * radius + 1;
        allChunks.reserve(size_t(side) * side);
        for (int32_t dx = -radius; dx <= radius; ++dx)
          for (int32_t dz = -radius; dz <= radius; ++dz)
            allChunks.push_back({cx + dx, cz + dz});
        log->logf("[Step 3] %zu chunks (%d×%d)", allChunks.size(), side, side);

        const int32_t sectionsPerCol = spec.sectionsPerColumn();
        const size_t totalSections = allChunks.size() * sectionsPerCol;

        // chunkKey lambda (供 Beardifier 查找)
        auto chunkKey = [](int32_t cx2, int32_t cz2) -> int64_t
        {
          return (static_cast<int64_t>(cx2) << 32) | static_cast<uint32_t>(cz2);
        };

        // 載入 Beardifier 數據 (benchmark 模式)
        std::unordered_map<int64_t, LoadedBeardifierChunk> beardifierMap;
        bool hasBeardifierData = false;
        if (useBenchmark)
        {
          beardifierMap = loadBeardifierData(benchCfg.benchmarkDir);
          hasBeardifierData = !beardifierMap.empty();
          log->logf("  Beardifier data: %zu chunks with structures", beardifierMap.size());
        }
        // DEBUG: uncomment to test without beardifier
        // hasBeardifierData = false; beardifierMap.clear();

        // ====== Step 4: World + Pipeline 設定 ======
        const size_t batchChunks = spec.maxColumnsPerBatch;
        const size_t pipelineBatch = batchChunks * 4;
        log->logf("[Step 4] Pipeline mode: %zu chunks in batches of %zu (pipeline=%zu, pool)",
                  allChunks.size(), batchChunks, pipelineBatch);

        // 建立 World — 提供 ChunkColumn 分頁池管理
        crust::World world(0, false, "PipelineTest");
        log->log("  World created with paged SectionPool");

        // ====== Benchmark 輸出目錄 ======
        std::string blockResultsDir, biomeResultsDir;
        if (useBenchmark)
        {
          blockResultsDir = outputDir + "/gpu_block_results";
          biomeResultsDir = outputDir + "/gpu_biome_results";
          fs::create_directories(blockResultsDir);
          fs::create_directories(biomeResultsDir);
        }

        // ====== Step 5: 雙 Pass (3-Thread Pipeline, ChunkColumn 流式批次) ======
        struct StageStats
        {
          double totalTimeMs = 0;
          size_t sectionsCompleted = 0;
          uint64_t nonAirBlocks = 0;
        };
        StageStats stats[2];
        // Ring 容量必須 >= chunk 總數，避免 slot 重用導致 BeardifierJob 的
        // originalRequest 指標失效 (beardifier readback 寫入已被覆寫的 slot → crash)
        const uint32_t ringCap = static_cast<uint32_t>(allChunks.size()) + 64;

        for (int pass = 0; pass < 2; ++pass) // DEBUG: 2 passes to reproduce crash
        {
          log->logf("[Step 5] Pass %d: %s", pass + 1,
                    pass == 0 ? "Output + Statistics" : "Pure Performance");
          log->flush();

          // 建立 Ring + PipelineExecutor (每 pass 新建)
          auto ring = std::make_unique<GpuGenRequestRing>(
              0, ringCap, spec.minSectionY(), spec.maxSectionY());
          auto *ringPtr = ring.get();

          // Beardifier 提交環 (benchmark + 有結構數據時啟用)
          std::unique_ptr<BeardifierSubmitRing> beardRing;
          BeardifierSubmitRing *beardRingPtr = nullptr;
          if (hasBeardifierData)
          {
            beardRing = std::make_unique<BeardifierSubmitRing>(
                0, static_cast<uint32_t>(beardifierMap.size()) + 64, 4096);
            beardRingPtr = beardRing.get();
            beardRingPtr->getHeader()->flags = BeardifierRingHeader::FLAG_ACTIVE;
          }

          GpuPipelineExecutor executor(static_cast<uint32_t>(pipelineBatch));
          executor.addWorld(0, &gen, ringPtr, nullptr);
          executor.start();

          auto t0 = std::chrono::high_resolution_clock::now();
          GpuGenRingHeader *hdr = ringPtr->getHeader();
          GpuGenRequest *reqBase = reinterpret_cast<GpuGenRequest *>(
              reinterpret_cast<uint8_t *>(ringPtr->getSharedMemory()) + sizeof(GpuGenRingHeader));

          uint64_t nonAir = 0;
          size_t totalProcessedExpected = 0;
          size_t totalBatchCount = (allChunks.size() + pipelineBatch - 1) / pipelineBatch;
          auto passStart = std::chrono::high_resolution_clock::now();

          // 流式批次迴圈 (以 pipelineBatch 為單位,讓 GPU 流水線充分重疊)
          for (size_t bStart = 0; bStart < allChunks.size(); bStart += pipelineBatch)
          {
            size_t bEnd = std::min(bStart + pipelineBatch, allChunks.size());
            size_t bCount = bEnd - bStart;

            // 分配 ChunkColumn (分頁池管理,重用已釋放的頁)
            std::vector<::crust::ChunkColumn *> batchColumns(bCount);
            for (size_t ci = 0; ci < bCount; ++ci)
            {
              batchColumns[ci] = world.getOrCreateColumn(
                  allChunks[bStart + ci].x, allChunks[bStart + ci].z);
            }

            // 寫入本批次到 ring buffer (columnAddr = 真正的 ChunkColumn*)
            size_t beardifierCountInBatch = 0;
            for (size_t ci = 0; ci < bCount; ++ci)
            {
              for (;;)
              {
                uint32_t w = hdr->writeIndex.load(std::memory_order_relaxed);
                uint32_t r = hdr->readIndex.load(std::memory_order_acquire);
                uint32_t used = w - r;  // 单调递增索引, 直接相减
                if (used < ringCap - 1)
                  break;
                std::this_thread::sleep_for(std::chrono::microseconds(100));
              }
              uint32_t wi = hdr->writeIndex.load(std::memory_order_relaxed);
              auto &req = reqBase[wi % ringCap];
              int32_t cx2 = allChunks[bStart + ci].x;
              int32_t cz2 = allChunks[bStart + ci].z;
              req.chunkX = cx2;
              req.chunkZ = cz2;
              req.sectionMask = 0x00FFFFFF;
              req.requestId = static_cast<uint16_t>(bStart + ci);
              req.columnAddr = reinterpret_cast<uint64_t>(batchColumns[ci]);
              req.status = GPU_GEN_STATUS_PENDING;
              req.priority = GPU_GEN_PRIORITY_NORMAL;
              req.playerDistance = 0;
              req.unlockValue = 0;

              // 設置 beardifierMask (若此 chunk 有結構數據)
              auto bit = beardifierMap.find(chunkKey(cx2, cz2));
              if (bit != beardifierMap.end())
              {
                req.beardifierMask = bit->second.affectedSectionMask;
                beardifierCountInBatch++;
              }
              else
              {
                req.beardifierMask = 0;
              }
              hdr->writeIndex.store(wi + 1, std::memory_order_release);  // 单调递增, 不回绕
            }

            // 寫入 Beardifier 結構數據到 BeardifierSubmitRing
            if (beardRingPtr && beardifierCountInBatch > 0)
            {
              auto *bhdr = beardRingPtr->getHeader();
              for (size_t ci = 0; ci < bCount; ++ci)
              {
                int32_t cx2 = allChunks[bStart + ci].x;
                int32_t cz2 = allChunks[bStart + ci].z;
                auto bit = beardifierMap.find(chunkKey(cx2, cz2));
                if (bit == beardifierMap.end())
                  continue;
                auto &lbc = bit->second;

                uint32_t bwi = bhdr->writeIndex.load(std::memory_order_relaxed);
                auto *slotHdr = beardRingPtr->getSlotHeader(bwi % bhdr->capacity);
                slotHdr->chunkX = lbc.chunkX;
                slotHdr->chunkZ = lbc.chunkZ;
                slotHdr->requestId = uint32_t(bStart + ci);
                slotHdr->affectedSectionMask = lbc.affectedSectionMask;
                slotHdr->rigidCount = static_cast<uint32_t>(lbc.rigids.size());
                slotHdr->junctionCount = static_cast<uint32_t>(lbc.junctions.size());
                size_t rigidBytes = lbc.rigids.size() * sizeof(BeardifierRigid);
                size_t junctionBytes = lbc.junctions.size() * sizeof(BeardifierJunction);
                slotHdr->totalDataBytes = static_cast<uint32_t>(rigidBytes + junctionBytes);
                slotHdr->status = BeardifierSlotHeader::SLOT_PENDING;

                // 寫入 data 區: Rigid[] + Junction[]
                uint8_t *dataPtr = const_cast<uint8_t *>(
                    beardRingPtr->getSlotData(bwi % bhdr->capacity));
                if (rigidBytes > 0)
                  std::memcpy(dataPtr, lbc.rigids.data(), rigidBytes);
                if (junctionBytes > 0)
                  std::memcpy(dataPtr + rigidBytes, lbc.junctions.data(), junctionBytes);

                bhdr->writeIndex.store(bwi + 1, std::memory_order_release);  // 单调递增, 不回绕
              }
            }

            totalProcessedExpected += bCount;

            // 進度日誌 (每 5 批或首批)
            size_t batchIdx = bStart / pipelineBatch;
            if (batchIdx == 0 || batchIdx % 10 == 0)
            {
              auto now = std::chrono::high_resolution_clock::now();
              double elapsedSec = std::chrono::duration<double>(now - passStart).count();
              log->logf("  [batch %zu/%zu] submitted %zu chunks, elapsed %.1fs",
                        batchIdx + 1, totalBatchCount, totalProcessedExpected, elapsedSec);
              log->flush();
            }

            // 等待本批次完成 (pipeline executor 推進 totalProcessed)
            // 注意: totalProcessed 會因 Beardifier Job 完成而雙重計數，
            // 必須減去 beardifierChunks 才能得到真正的 chunk 完成數
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
            while (executor.getTotalProcessed() - executor.getBeardifierChunks() < totalProcessedExpected)
            {
              if (std::chrono::steady_clock::now() > deadline)
              {
                log->logf("TIMEOUT batch %zu: %llu/%zu (totalSections=%llu)",
                          bStart / batchChunks,
                          (unsigned long long)executor.getTotalProcessed(),
                          totalProcessedExpected,
                          (unsigned long long)executor.getTotalSections());
                log->flush();
                break;
              }
              std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            // 等待 Beardifier 完成 (所有 request 的 status 必須為 COMPLETE)
            // Beardifier 重算在 normal job 之後異步執行，需要額外等待
            if (beardifierCountInBatch > 0)
            {
              auto bDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
              for (size_t ci = 0; ci < bCount; ++ci)
              {
                int32_t cx2 = allChunks[bStart + ci].x;
                int32_t cz2 = allChunks[bStart + ci].z;
                if (beardifierMap.count(chunkKey(cx2, cz2)) == 0)
                  continue;
                // 查找此 request 在 ring 中的 slot
                // requestId == bStart + ci
                uint16_t rid = static_cast<uint16_t>(bStart + ci);
                // 掃描 ring 中最近寫入的 slot 查找 requestId
                for (size_t k = 0; k < ringCap; ++k)
                {
                  if (reqBase[k].requestId == rid)
                  {
                    while (reqBase[k].status != GPU_GEN_STATUS_COMPLETE)
                    {
                      if (std::chrono::steady_clock::now() > bDeadline)
                      {
                        log->logf("BEARD TIMEOUT chunk(%d,%d) reqId=%u status=%d",
                                  cx2, cz2, rid, reqBase[k].status);
                        log->flush();
                        goto beardifier_timeout;
                      }
                      std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    break;
                  }
                }
              }
            beardifier_timeout:;
            }

            // 統計非空氣方塊 (從 ChunkColumn 的 SectionData 讀取)
            const int32_t minSY = spec.minSectionY();
            for (size_t ci = 0; ci < bCount; ++ci)
            {
              for (int32_t s = 0; s < sectionsPerCol; ++s)
              {
                int32_t sectionY = minSY + s;
                SectionData *sd = batchColumns[ci]->getSectionData(sectionY);
                if (!sd)
                  continue;
                for (int b = 0; b < 4096; ++b)
                  if (sd->blocks[b] != 0)
                    nonAir++;
              }
            }

            // 導出 (pass 0 + benchmark)
            if (pass == 0 && useBenchmark && !blockResultsDir.empty())
            {
              for (size_t ci = 0; ci < bCount; ++ci)
              {
                size_t globalCi = bStart + ci;
                std::vector<uint16_t> chunkBlockData(sectionsPerCol * 4096);
                for (int32_t sy = 0; sy < sectionsPerCol; ++sy)
                {
                  int32_t sectionY = minSY + sy;
                  SectionData *sd = batchColumns[ci]->getSectionData(sectionY);
                  if (sd)
                    std::memcpy(chunkBlockData.data() + sy * 4096,
                                sd->blocks, 4096 * sizeof(uint16_t));
                }
                std::string blockPath = blockResultsDir + "/chunk_" +
                                        std::to_string(allChunks[globalCi].x) + "_" +
                                        std::to_string(allChunks[globalCi].z) + ".bin";
                std::ofstream bf(blockPath, std::ios::binary);
                if (bf)
                  bf.write(reinterpret_cast<const char *>(chunkBlockData.data()),
                           chunkBlockData.size() * sizeof(uint16_t));

                std::vector<uint16_t> biomeIds(sectionsPerCol * 64);
                for (int32_t sy = 0; sy < sectionsPerCol; ++sy)
                {
                  int32_t sectionY = minSY + sy;
                  SectionData *sd = batchColumns[ci]->getSectionData(sectionY);
                  if (sd)
                  {
                    auto &hdr2 = sd->header;
                    for (int i = 0; i < 64; ++i)
                    {
                      uint8_t pIdx = hdr2.biome_indices[i];
                      biomeIds[sy * 64 + i] = (pIdx < 16) ? hdr2.biome_palette[pIdx] : 0;
                    }
                  }
                }
                std::string biomePath = biomeResultsDir + "/chunk_" +
                                        std::to_string(allChunks[globalCi].x) + "_" +
                                        std::to_string(allChunks[globalCi].z) + ".bin";
                std::ofstream bmf(biomePath, std::ios::binary);
                if (bmf)
                  bmf.write(reinterpret_cast<const char *>(biomeIds.data()),
                            biomeIds.size() * sizeof(uint16_t));
              }
            }

            // 釋放本批次的 ChunkColumn (歸還分頁池,記憶體可重用)
            for (size_t ci = 0; ci < bCount; ++ci)
            {
              world.unloadChunk(allChunks[bStart + ci].x, allChunks[bStart + ci].z);
            }
          } // end batch loop

          auto t1 = std::chrono::high_resolution_clock::now();
          // 等待所有 readback 完成 (包括最後的 beardifier 重算)
          // totalProcessed - beardifierChunks == allChunks.size() 表示所有普通 job 完成
          // 但 beardifier job 可能还在 readback queue 中
          {
            auto drainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            size_t expectedWithBeard = allChunks.size() + (hasBeardifierData ? beardifierMap.size() : 0);
            while (executor.getTotalProcessed() < expectedWithBeard)
            {
              if (std::chrono::steady_clock::now() > drainDeadline)
              {
                log->logf("  Pass %d: drain timeout! processed=%llu expected=%zu",
                          pass+1, (unsigned long long)executor.getTotalProcessed(), expectedWithBeard);
                log->flush();
                break;
              }
              std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
          }
          log->logf("  Pass %d batch loop done, stopping executor...", pass + 1);
          log->flush();
          executor.stop();

          stats[pass].totalTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
          // getTotalSections() 包含 beardifier 重算的 section，需減去
          stats[pass].sectionsCompleted = executor.getTotalSections() - executor.getBeardifierSections();
          stats[pass].nonAirBlocks = nonAir;

          log->logf("  Pipeline: %zu sections in %.1f ms (%.0f chunks/s, %.0f sec/s)",
                    stats[pass].sectionsCompleted, stats[pass].totalTimeMs,
                    allChunks.size() * 1000.0 / std::max(stats[pass].totalTimeMs, 0.001),
                    stats[pass].sectionsCompleted * 1000.0 / std::max(stats[pass].totalTimeMs, 0.001));
          if (hasBeardifierData)
            log->logf("  Beardifier: %llu chunks, %llu re-computed sections",
                      (unsigned long long)executor.getBeardifierChunks(),
                      (unsigned long long)executor.getBeardifierSections());
          if (pass == 0 && useBenchmark)
            log->logf("  Exported %zu chunks", allChunks.size());
        }

        // ====== Step 6: 性能統計 ======
        auto &s2 = stats[1];
        size_t nChunks = allChunks.size();

        log->log("");
        log->log("========================================");
        log->log("PERFORMANCE STATISTICS (Pass 2 - Pure Performance)");
        log->log("========================================");
        log->logf("Test Area: radius %d chunks (diameter %d)", radius, radius * 2);
        log->logf("Total Chunks: %zu", nChunks);
        log->logf("Total Sections: %zu", s2.sectionsCompleted);
        log->log("");
        log->log("Total Pipeline (3-Thread, ChunkColumn Pool):");
        log->logf("  Time: %.1f ms", s2.totalTimeMs);
        log->logf("  Throughput: %.1f chunks/sec",
                  nChunks * 1000.0 / std::max(s2.totalTimeMs, 0.001));
        log->logf("  Throughput: %.1f sections/sec",
                  s2.sectionsCompleted * 1000.0 / std::max(s2.totalTimeMs, 0.001));
        log->logf("  Non-air blocks: %llu (%.1f%%)",
                  s2.nonAirBlocks,
                  s2.nonAirBlocks * 100.0 / std::max(s2.sectionsCompleted * 4096ULL, 1ULL));

        if (useBenchmark)
        {
          auto &s1 = stats[0];
          std::string jsonPath = outputDir + "/performance_stats_scheduler.json";
          std::ofstream jf(jsonPath);
          if (jf)
          {
            jf << "{\n";
            jf << "  \"testArea\": {\n";
            jf << "    \"centerX\": " << cx << ",\n";
            jf << "    \"centerZ\": " << cz << ",\n";
            jf << "    \"radius\": " << radius << ",\n";
            jf << "    \"totalChunks\": " << nChunks << ",\n";
            jf << "    \"totalSections\": " << s2.sectionsCompleted << "\n";
            jf << "  },\n";
            jf << "  \"pass1\": {\n";
            jf << "    \"description\": \"Output + Statistics\",\n";
            jf << "    \"totalTimeMs\": " << s1.totalTimeMs << ",\n";
            jf << "    \"throughputChunks\": "
               << (nChunks * 1000.0 / std::max(s1.totalTimeMs, 0.001)) << ",\n";
            jf << "    \"throughputSections\": "
               << (s1.sectionsCompleted * 1000.0 / std::max(s1.totalTimeMs, 0.001)) << "\n";
            jf << "  },\n";
            jf << "  \"pass2\": {\n";
            jf << "    \"description\": \"Pure Performance Test\",\n";
            jf << "    \"totalTimeMs\": " << s2.totalTimeMs << ",\n";
            jf << "    \"throughputChunks\": "
               << (nChunks * 1000.0 / std::max(s2.totalTimeMs, 0.001)) << ",\n";
            jf << "    \"throughputSections\": "
               << (s2.sectionsCompleted * 1000.0 / std::max(s2.totalTimeMs, 0.001)) << "\n";
            jf << "  },\n";
            jf << "  \"nonAirBlocks\": " << s2.nonAirBlocks << ",\n";
            jf << "  \"nonAirBlocksPercent\": "
               << (s2.nonAirBlocks * 100.0 / std::max(s2.sectionsCompleted * 4096ULL, 1ULL)) << "\n";
            jf << "}\n";
            log->logf("Performance stats exported to: %s", jsonPath.c_str());
          }
        }

        EXPECT_GT(stats[0].nonAirBlocks, 0u) << "No non-air blocks generated";
        EXPECT_EQ(stats[0].sectionsCompleted, totalSections) << "Not all sections completed";

        gen.shutdown();

        log->log("Scheduler integration test COMPLETED");
      }

    } // namespace test
  } // namespace gpu
} // namespace crust
