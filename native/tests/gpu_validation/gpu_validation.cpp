#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

struct WorldConfig {
  int minY = -64;
  int maxY = 320;
  int height = 384;
  int seaLevel = 63;
  int lavaLevel = -54;
  int noiseSizeHorizontal = 1;
  int noiseSizeVertical = 2;
  int64_t worldSeed = 0;
};

struct WorldgenOptions {
  bool enableAquifer = true;
  bool enableOreVein = true;
  bool enableBiomeOutput = true;
  bool enableBlockGeneration = true;
  bool enableBeardifier = false;
  bool enableTransferQueue = false;
  bool enableTimelineSemaphore = false;
  bool enableShaderCache = false;
  std::string phase3Variant = "current";
  int workgroupSize = 64;
  int maxColumnsPerBatch = 64;
  int regionPoolCapacity = 384;
};

struct SectionRequest {
  int chunkX = 0;
  int chunkZ = 0;
  int sectionY = 0;
};

struct ChunkPos {
  int x = 0;
  int z = 0;
};

struct WorldgenCase {
  std::string id = "unknown";
  int version = 1;
  fs::path casePath;
  fs::path irDir;
  std::string irDirFromCase;
  fs::path benchmarkDir;
  std::string benchmarkDirFromCase;
  WorldConfig config;
  WorldgenOptions options;
  std::vector<SectionRequest> sections;
  std::vector<ChunkPos> outputChunks;
};

struct Args {
  fs::path casePath;
  bool writeGolden = false;
  bool compareGolden = false;
  fs::path outDir;
  std::string producer = "archive";
  fs::path nativeLib;
};

void writeTextFile(const fs::path &path, const std::string &text);

std::string readTextFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error("failed to open " + path.string());
  }
  return std::string(std::istreambuf_iterator<char>(in), {});
}

std::vector<uint8_t> readBinaryFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error("failed to open " + path.string());
  }
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

void hashBytes(uint64_t &hash, const void *data, size_t size) {
  const auto *bytes = static_cast<const uint8_t *>(data);
  for (size_t i = 0; i < size; ++i) {
    hash ^= bytes[i];
    hash *= kFnvPrime;
  }
}

void hashString(uint64_t &hash, std::string_view value) {
  hashBytes(hash, value.data(), value.size());
}

std::string hex64(uint64_t value) {
  std::ostringstream out;
  out << std::hex << std::setfill('0') << std::setw(16) << value;
  return out.str();
}

std::string jsonEscape(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (char ch : value) {
    switch (ch) {
    case '\\': out += "\\\\"; break;
    case '"': out += "\\\""; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default: out += ch; break;
    }
  }
  return out;
}

std::optional<std::string> jsonString(const std::string &json, const std::string &key) {
  std::regex re("\"" + key + "\"\\s*:\\s*\"([^\"]*)\"");
  std::smatch match;
  if (std::regex_search(json, match, re)) {
    return match[1].str();
  }
  return std::nullopt;
}

std::optional<int64_t> jsonInt64(const std::string &json, const std::string &key) {
  std::regex re("\"" + key + "\"\\s*:\\s*(-?[0-9]+)");
  std::smatch match;
  if (std::regex_search(json, match, re)) {
    return std::stoll(match[1].str());
  }
  return std::nullopt;
}

std::optional<bool> jsonBool(const std::string &json, const std::string &key) {
  std::regex re("\"" + key + "\"\\s*:\\s*(true|false)");
  std::smatch match;
  if (std::regex_search(json, match, re)) {
    return match[1].str() == "true";
  }
  return std::nullopt;
}

std::string objectForKey(const std::string &json, const std::string &key) {
  const std::string needle = "\"" + key + "\"";
  size_t keyPos = json.find(needle);
  if (keyPos == std::string::npos) {
    return {};
  }
  size_t brace = json.find('{', keyPos + needle.size());
  if (brace == std::string::npos) {
    return {};
  }
  int depth = 0;
  for (size_t i = brace; i < json.size(); ++i) {
    if (json[i] == '{') {
      ++depth;
    } else if (json[i] == '}') {
      --depth;
      if (depth == 0) {
        return json.substr(brace, i - brace + 1);
      }
    }
  }
  return {};
}

std::string arrayForKey(const std::string &json, const std::string &key) {
  const std::string needle = "\"" + key + "\"";
  size_t keyPos = json.find(needle);
  if (keyPos == std::string::npos) {
    return {};
  }
  size_t bracket = json.find('[', keyPos + needle.size());
  if (bracket == std::string::npos) {
    return {};
  }
  int depth = 0;
  for (size_t i = bracket; i < json.size(); ++i) {
    if (json[i] == '[') {
      ++depth;
    } else if (json[i] == ']') {
      --depth;
      if (depth == 0) {
        return json.substr(bracket, i - bracket + 1);
      }
    }
  }
  return {};
}

fs::path resolvePath(const fs::path &baseFile, const std::string &rawPath) {
  fs::path path(rawPath);
  if (path.is_absolute()) {
    return fs::weakly_canonical(path);
  }
  return fs::weakly_canonical(baseFile.parent_path() / path);
}

WorldgenCase loadCase(const fs::path &casePath) {
  std::string json = readTextFile(casePath);
  WorldgenCase c;
  c.casePath = fs::weakly_canonical(casePath);
  c.id = jsonString(json, "id").value_or(c.id);
  c.version = static_cast<int>(jsonInt64(json, "version").value_or(c.version));
  c.irDirFromCase = jsonString(json, "irDir").value_or("../../testir/ir_export");
  c.irDir = resolvePath(c.casePath, c.irDirFromCase);
  if (auto benchmarkDir = jsonString(json, "benchmarkDir")) {
    c.benchmarkDirFromCase = *benchmarkDir;
    c.benchmarkDir = resolvePath(c.casePath, *benchmarkDir);
  }

  const std::string cfg = objectForKey(json, "config");
  c.config.minY = static_cast<int>(jsonInt64(cfg, "minY").value_or(c.config.minY));
  c.config.maxY = static_cast<int>(jsonInt64(cfg, "maxY").value_or(c.config.maxY));
  c.config.height = static_cast<int>(jsonInt64(cfg, "height").value_or(c.config.height));
  c.config.seaLevel = static_cast<int>(jsonInt64(cfg, "seaLevel").value_or(c.config.seaLevel));
  c.config.lavaLevel = static_cast<int>(jsonInt64(cfg, "lavaLevel").value_or(c.config.lavaLevel));
  c.config.noiseSizeHorizontal = static_cast<int>(jsonInt64(cfg, "noiseSizeHorizontal").value_or(c.config.noiseSizeHorizontal));
  c.config.noiseSizeVertical = static_cast<int>(jsonInt64(cfg, "noiseSizeVertical").value_or(c.config.noiseSizeVertical));
  c.config.worldSeed = jsonInt64(cfg, "worldSeed").value_or(c.config.worldSeed);

  const std::string opt = objectForKey(json, "options");
  c.options.enableAquifer = jsonBool(opt, "enableAquifer").value_or(c.options.enableAquifer);
  c.options.enableOreVein = jsonBool(opt, "enableOreVein").value_or(c.options.enableOreVein);
  c.options.enableBiomeOutput = jsonBool(opt, "enableBiomeOutput").value_or(c.options.enableBiomeOutput);
  c.options.enableBlockGeneration = jsonBool(opt, "enableBlockGeneration").value_or(c.options.enableBlockGeneration);
  c.options.enableBeardifier = jsonBool(opt, "enableBeardifier").value_or(c.options.enableBeardifier);
  c.options.enableTransferQueue = jsonBool(opt, "enableTransferQueue").value_or(c.options.enableTransferQueue);
  c.options.enableTimelineSemaphore = jsonBool(opt, "enableTimelineSemaphore").value_or(c.options.enableTimelineSemaphore);
  c.options.enableShaderCache = jsonBool(opt, "enableShaderCache").value_or(c.options.enableShaderCache);
  c.options.phase3Variant = jsonString(opt, "phase3Variant").value_or(c.options.phase3Variant);
  c.options.workgroupSize = static_cast<int>(jsonInt64(opt, "workgroupSize").value_or(c.options.workgroupSize));
  c.options.maxColumnsPerBatch = static_cast<int>(jsonInt64(opt, "maxColumnsPerBatch").value_or(c.options.maxColumnsPerBatch));
  c.options.regionPoolCapacity = static_cast<int>(jsonInt64(opt, "regionPoolCapacity").value_or(c.options.regionPoolCapacity));

  const std::string sectionArray = arrayForKey(json, "sectionRequests");
  std::regex sectionRe("\\{[^\\}]*\"chunkX\"\\s*:\\s*(-?[0-9]+)[^\\}]*\"chunkZ\"\\s*:\\s*(-?[0-9]+)[^\\}]*\"sectionY\"\\s*:\\s*(-?[0-9]+)[^\\}]*\\}");
  for (std::sregex_iterator it(sectionArray.begin(), sectionArray.end(), sectionRe), end; it != end; ++it) {
    SectionRequest req;
    req.chunkX = std::stoi((*it)[1].str());
    req.chunkZ = std::stoi((*it)[2].str());
    req.sectionY = std::stoi((*it)[3].str());
    c.sections.push_back(req);
  }

  const std::string outputChunkArray = arrayForKey(json, "outputChunks");
  std::regex chunkRe("\\{[^\\}]*\"x\"\\s*:\\s*(-?[0-9]+)[^\\}]*\"z\"\\s*:\\s*(-?[0-9]+)[^\\}]*\\}");
  for (std::sregex_iterator it(outputChunkArray.begin(), outputChunkArray.end(), chunkRe), end; it != end; ++it) {
    ChunkPos chunk;
    chunk.x = std::stoi((*it)[1].str());
    chunk.z = std::stoi((*it)[2].str());
    c.outputChunks.push_back(chunk);
  }

  const std::string columnArray = arrayForKey(json, "chunkColumns");
  std::vector<ChunkPos> columns;
  for (std::sregex_iterator it(columnArray.begin(), columnArray.end(), chunkRe), end; it != end; ++it) {
    ChunkPos chunk;
    chunk.x = std::stoi((*it)[1].str());
    chunk.z = std::stoi((*it)[2].str());
    columns.push_back(chunk);
  }
  if (c.sections.empty() && !columns.empty()) {
    const int sectionsPerColumn = c.config.height / 16;
    const int minSectionY = c.config.minY / 16;
    for (const auto &chunk : columns) {
      for (int sy = 0; sy < sectionsPerColumn; ++sy) {
        c.sections.push_back({chunk.x, chunk.z, minSectionY + sy});
      }
    }
  }
  if (c.outputChunks.empty() && !columns.empty()) {
    c.outputChunks = std::move(columns);
  }
  return c;
}

void hashInt(uint64_t &hash, int64_t value) {
  hashString(hash, std::to_string(value));
  hashString(hash, ";");
}

void hashHex64(uint64_t &hash, uint64_t value) {
  hashString(hash, hex64(value));
  hashString(hash, ";");
}

uint64_t hashFile(const fs::path &path) {
  auto bytes = readBinaryFile(path);
  uint64_t hash = kFnvOffset;
  hashString(hash, path.filename().string());
  hashString(hash, "\n");
  hashBytes(hash, bytes.data(), bytes.size());
  return hash;
}

std::vector<fs::path> listCaseInputFiles(const WorldgenCase &c) {
  std::vector<fs::path> files;
  if (fs::exists(c.irDir)) {
    for (const auto &entry : fs::directory_iterator(c.irDir)) {
      const auto ext = entry.path().extension().string();
      if (entry.is_regular_file() && (ext == ".bin" || ext == ".json")) {
        files.push_back(fs::weakly_canonical(entry.path()));
      }
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

uint64_t hashInputFiles(const WorldgenCase &c) {
  uint64_t hash = kFnvOffset;
  for (const auto &file : listCaseInputFiles(c)) {
    const uint64_t fileHash = hashFile(file);
    hashString(hash, file.filename().string());
    hashInt(hash, static_cast<int64_t>(fs::file_size(file)));
    hashHex64(hash, fileHash);
  }
  return hash;
}

uint64_t hashChunkFiles(const WorldgenCase &c, const std::string &subdir) {
  if (c.benchmarkDir.empty() || c.outputChunks.empty()) {
    return 0;
  }

  uint64_t hash = kFnvOffset;
  hashString(hash, "worldgen-output-chunks-v1;");
  hashString(hash, subdir);
  hashString(hash, ";");
  for (const auto &chunk : c.outputChunks) {
    const std::string fileName = "chunk_" + std::to_string(chunk.x) + "_" + std::to_string(chunk.z) + ".bin";
    const fs::path filePath = c.benchmarkDir / subdir / fileName;
    if (!fs::exists(filePath)) {
      throw std::runtime_error("missing GPU output chunk file: " + filePath.string());
    }
    const uint64_t fileHash = hashFile(filePath);
    hashString(hash, fileName);
    hashInt(hash, static_cast<int64_t>(fs::file_size(filePath)));
    hashHex64(hash, fileHash);
  }
  return hash;
}

ChunkPos firstOutputChunk(const WorldgenCase &c) {
  if (!c.outputChunks.empty()) {
    return c.outputChunks.front();
  }
  if (!c.sections.empty()) {
    return {c.sections.front().chunkX, c.sections.front().chunkZ};
  }
  return {0, 0};
}

std::vector<ChunkPos> uniqueOutputChunks(const WorldgenCase &c) {
  std::map<std::pair<int, int>, ChunkPos> chunks;
  for (const auto &chunk : c.outputChunks) {
    chunks[{chunk.x, chunk.z}] = chunk;
  }
  if (chunks.empty()) {
    for (const auto &section : c.sections) {
      chunks[{section.chunkX, section.chunkZ}] = {section.chunkX, section.chunkZ};
    }
  }

  std::vector<ChunkPos> out;
  out.reserve(chunks.size());
  for (const auto &entry : chunks) {
    out.push_back(entry.second);
  }
  return out;
}

int radiusCoveringChunks(const ChunkPos &center, const std::vector<ChunkPos> &chunks) {
  int radius = 0;
  for (const auto &chunk : chunks) {
    radius = std::max(radius, std::abs(chunk.x - center.x));
    radius = std::max(radius, std::abs(chunk.z - center.z));
  }
  return radius;
}

fs::path validationRootFor(const WorldgenCase &c) {
  return c.casePath.parent_path().parent_path();
}

fs::path defaultOutDirFor(const WorldgenCase &c, const fs::path &outDir) {
  return outDir.empty() ? validationRootFor(c) / "out" : outDir;
}

fs::path repoRootFor(const WorldgenCase &c) {
  fs::path p = c.casePath;
  for (int i = 0; i < 5 && p.has_parent_path(); ++i) {
    p = p.parent_path();
  }
  return p;
}

fs::path defaultNativeLibFor(const WorldgenCase &c) {
#if defined(_WIN32)
  return repoRootFor(c) / "run" / "native" / "crust_native.dll";
#elif defined(__APPLE__)
  return repoRootFor(c) / "run" / "native" / "libcrust_native.dylib";
#else
  return repoRootFor(c) / "run" / "native" / "libcrust_native.so";
#endif
}

void copyDirectoryContents(const fs::path &src, const fs::path &dst) {
  if (!fs::exists(src)) {
    throw std::runtime_error("source directory does not exist: " + src.string());
  }
  fs::create_directories(dst);
  for (const auto &entry : fs::recursive_directory_iterator(src)) {
    const fs::path rel = fs::relative(entry.path(), src);
    const fs::path target = dst / rel;
    if (entry.is_directory()) {
      fs::create_directories(target);
    } else if (entry.is_regular_file()) {
      fs::create_directories(target.parent_path());
      fs::copy_file(entry.path(), target, fs::copy_options::overwrite_existing);
    }
  }
}

struct CrustRunnerProgress {
  int32_t status;
  int32_t phase;
  int32_t chunksProcessed;
  int32_t totalChunks;
  int32_t currentBatch;
  int32_t totalBatches;
  double elapsedMs;
  double pass1ThroughputChunks;
  double pass2ThroughputChunks;
  uint64_t nonAirBlocks;
  double nonAirPercent;
};

constexpr int kRunnerRunning = 1;
constexpr int kRunnerComplete = 2;
constexpr int kRunnerError = 3;
constexpr int kModePass1Only = 1;

class NativeRunnerLibrary {
public:
  explicit NativeRunnerLibrary(const fs::path &path) : path_(path) {
#if defined(_WIN32)
    handle_ = LoadLibraryW(path.wstring().c_str());
#else
    handle_ = dlopen(path.string().c_str(), RTLD_NOW);
#endif
    if (!handle_) {
      throw std::runtime_error("failed to load native library: " + path.string());
    }

    create = symbol<CreateFn>("crust_runner_create");
    destroy = symbol<DestroyFn>("crust_runner_destroy");
    isValid = symbol<IsValidFn>("crust_runner_is_valid");
    start = symbol<StartFn>("crust_runner_start");
    setMode = symbol<SetModeFn>("crust_runner_set_mode");
    getStatus = symbol<GetStatusFn>("crust_runner_get_status");
    getProgress = symbol<GetProgressFn>("crust_runner_get_progress");
    getError = symbol<GetErrorFn>("crust_runner_get_error");
  }

  ~NativeRunnerLibrary() {
#if defined(_WIN32)
    if (handle_) {
      FreeLibrary(static_cast<HMODULE>(handle_));
    }
#else
    if (handle_) {
      dlclose(handle_);
    }
#endif
  }

  NativeRunnerLibrary(const NativeRunnerLibrary &) = delete;
  NativeRunnerLibrary &operator=(const NativeRunnerLibrary &) = delete;

  using CreateFn = void *(*)(const char *);
  using DestroyFn = void (*)(void *);
  using IsValidFn = int (*)(void *);
  using StartFn = int (*)(void *);
  using SetModeFn = void (*)(void *, int);
  using GetStatusFn = int (*)(void *);
  using GetProgressFn = void (*)(void *, CrustRunnerProgress *);
  using GetErrorFn = const char *(*)(void *);

  CreateFn create = nullptr;
  DestroyFn destroy = nullptr;
  IsValidFn isValid = nullptr;
  StartFn start = nullptr;
  SetModeFn setMode = nullptr;
  GetStatusFn getStatus = nullptr;
  GetProgressFn getProgress = nullptr;
  GetErrorFn getError = nullptr;

private:
  template <typename T>
  T symbol(const char *name) {
#if defined(_WIN32)
    auto *ptr = reinterpret_cast<T>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    auto *ptr = reinterpret_cast<T>(dlsym(handle_, name));
#endif
    if (!ptr) {
      throw std::runtime_error("native library is missing symbol: " + std::string(name));
    }
    return ptr;
  }

  fs::path path_;
  void *handle_ = nullptr;
};

void writeRunnerMetadata(const WorldgenCase &c, const fs::path &path, const ChunkPos &center, int radius) {
  const int64_t side = static_cast<int64_t>(radius) * 2 + 1;
  std::ostringstream out;
  out << "{\n";
  out << "  \"seed\": " << c.config.worldSeed << ",\n";
  out << "  \"centerX\": " << center.x << ",\n";
  out << "  \"centerZ\": " << center.z << ",\n";
  out << "  \"radius\": " << radius << ",\n";
  out << "  \"chunkCount\": " << (side * side) << ",\n";
  out << "  \"source\": \"gpu_validation native-live\"\n";
  out << "}\n";
  writeTextFile(path, out.str());
}

fs::path prepareNativeLiveBenchmarkDir(const WorldgenCase &c, const fs::path &outDir) {
  const fs::path liveRoot = defaultOutDirFor(c, outDir) / "live-native" / c.id;
  const fs::path canonicalLiveRoot = fs::weakly_canonical(liveRoot.parent_path()) / liveRoot.filename();
  const fs::path allowedRoot = fs::weakly_canonical(defaultOutDirFor(c, outDir));
  if (canonicalLiveRoot.string().find(allowedRoot.string()) != 0) {
    throw std::runtime_error("refusing to prepare native-live directory outside validation out dir: " + canonicalLiveRoot.string());
  }
  fs::remove_all(canonicalLiveRoot);
  fs::create_directories(canonicalLiveRoot);
  copyDirectoryContents(c.irDir, canonicalLiveRoot / "ir");

  const std::vector<ChunkPos> chunks = uniqueOutputChunks(c);
  const ChunkPos center = firstOutputChunk(c);
  const int radius = radiusCoveringChunks(center, chunks);
  writeRunnerMetadata(c, canonicalLiveRoot / "metadata.json", center, radius);
  return canonicalLiveRoot;
}

void runNativeLiveProducer(const WorldgenCase &c, const Args &args, fs::path &liveBenchmarkDir) {
  const fs::path nativeLib = args.nativeLib.empty() ? defaultNativeLibFor(c) : args.nativeLib;
  if (!fs::exists(nativeLib)) {
    throw std::runtime_error("native library does not exist: " + nativeLib.string());
  }

  liveBenchmarkDir = prepareNativeLiveBenchmarkDir(c, args.outDir);
  NativeRunnerLibrary lib(nativeLib);
  void *runner = lib.create(liveBenchmarkDir.string().c_str());
  if (!runner) {
    throw std::runtime_error("crust_runner_create returned null for " + liveBenchmarkDir.string());
  }
  struct RunnerGuard {
    NativeRunnerLibrary &lib;
    void *runner;
    ~RunnerGuard() { lib.destroy(runner); }
  } guard{lib, runner};

  if (!lib.isValid(runner)) {
    throw std::runtime_error("native-live benchmark directory is invalid: " + liveBenchmarkDir.string());
  }
  lib.setMode(runner, kModePass1Only);
  if (!lib.start(runner)) {
    const char *err = lib.getError(runner);
    throw std::runtime_error(std::string("failed to start native-live runner: ") + (err ? err : "<no error>"));
  }

  CrustRunnerProgress last{};
  while (true) {
    const int status = lib.getStatus(runner);
    lib.getProgress(runner, &last);
    if (status == kRunnerComplete) {
      std::cout << "native-live completed: " << last.chunksProcessed << "/" << last.totalChunks
                << " chunks, " << std::fixed << std::setprecision(1) << last.elapsedMs << " ms\n";
      return;
    }
    if (status == kRunnerError) {
      const char *err = lib.getError(runner);
      throw std::runtime_error(std::string("native-live runner failed: ") + (err ? err : "<no error>"));
    }
    if (status != kRunnerRunning) {
      throw std::runtime_error("native-live runner entered unexpected status: " + std::to_string(status));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

uint64_t hashPipelineSpec(const WorldgenCase &c) {
  uint64_t hash = kFnvOffset;
  hashString(hash, "worldgen-pipeline-spec-v1;");
  hashInt(hash, c.config.minY);
  hashInt(hash, c.config.maxY);
  hashInt(hash, c.config.height);
  hashInt(hash, c.config.seaLevel);
  hashInt(hash, c.config.lavaLevel);
  hashInt(hash, c.config.noiseSizeHorizontal);
  hashInt(hash, c.config.noiseSizeVertical);
  hashInt(hash, c.config.worldSeed);
  hashInt(hash, c.options.enableAquifer);
  hashInt(hash, c.options.enableOreVein);
  hashInt(hash, c.options.enableBiomeOutput);
  hashInt(hash, c.options.enableBlockGeneration);
  hashInt(hash, c.options.enableBeardifier);
  hashString(hash, c.options.phase3Variant);
  hashInt(hash, c.options.workgroupSize);
  hashInt(hash, c.options.maxColumnsPerBatch);
  hashInt(hash, c.options.regionPoolCapacity);
  hashInt(hash, static_cast<int64_t>(c.sections.size()));
  for (const auto &section : c.sections) {
    hashInt(hash, section.chunkX);
    hashInt(hash, section.chunkZ);
    hashInt(hash, section.sectionY);
  }
  return hash;
}

struct ValidationBufferLayout {
  uint32_t sectionsPerColumn = 0;
  uint32_t blocksPerSection = 4096;
  uint32_t biomeSamplesPerSection = 64;
  uint32_t biomePaletteCapacity = 16;
  uint64_t sectionOutputStride = 12416;
  uint64_t sectionBlockOffset = 128;
  uint64_t sectionBlockBytes = 8192;
  uint64_t sectionLightBytes = 4096;
  uint32_t maxColumnsPerBatch = 0;
  uint32_t maxSectionsPerBatch = 0;
  uint64_t maxSectionOutputBytes = 0;
  uint32_t densityValuesPerSection = 4096;
  uint32_t densityChannelCount = 1;
  uint64_t densityChannelStrideBytes = 0;
  uint64_t densityOutputBytes = 0;
  uint64_t blockOutputBytes = 0;
  uint64_t blockStagingBytes = 0;
  uint64_t phase1TaskBytes = 0;
  uint64_t phase1PrefixSumBytes = 0;
  uint64_t phase2TaskBytes = 0;
  uint64_t phase2PrefixSumBytes = 0;
  uint64_t phase3TaskBytes = 0;
  uint64_t phase3PrefixSumBytes = 0;
  uint64_t columnInfoBytes = 0;
  uint64_t biomeTaskBytes = 0;
  uint64_t biomePrefixSumBytes = 0;
};

uint64_t prefixSumBytes(uint32_t maxTasks) {
  return (2ull + maxTasks + 1ull) * sizeof(uint32_t);
}

ValidationBufferLayout makeValidationBufferLayout(const WorldgenCase &c) {
  ValidationBufferLayout layout;
  layout.sectionsPerColumn = static_cast<uint32_t>(c.config.height / 16);
  layout.maxColumnsPerBatch = static_cast<uint32_t>(c.options.maxColumnsPerBatch);
  layout.maxSectionsPerBatch = layout.maxColumnsPerBatch * layout.sectionsPerColumn;
  layout.maxSectionOutputBytes = layout.maxSectionsPerBatch * layout.sectionOutputStride;
  layout.densityChannelCount = 3u;
  layout.densityChannelStrideBytes =
      static_cast<uint64_t>(layout.densityValuesPerSection) * layout.maxSectionsPerBatch * sizeof(float);
  layout.densityOutputBytes = layout.densityChannelStrideBytes * layout.densityChannelCount;
  layout.blockOutputBytes =
      static_cast<uint64_t>(layout.maxSectionsPerBatch) * layout.blocksPerSection * sizeof(uint16_t);
  layout.blockStagingBytes = layout.blockOutputBytes;
  layout.phase1TaskBytes = static_cast<uint64_t>(layout.maxColumnsPerBatch) * 64ull;
  layout.phase1PrefixSumBytes = prefixSumBytes(layout.maxColumnsPerBatch);
  layout.phase2TaskBytes = static_cast<uint64_t>(layout.maxSectionsPerBatch) * 32ull;
  layout.phase2PrefixSumBytes = prefixSumBytes(layout.maxSectionsPerBatch);
  layout.phase3TaskBytes = static_cast<uint64_t>(layout.maxSectionsPerBatch) * 64ull;
  layout.phase3PrefixSumBytes = prefixSumBytes(layout.maxSectionsPerBatch);
  layout.columnInfoBytes = static_cast<uint64_t>(layout.maxColumnsPerBatch) * 144ull;
  layout.biomeTaskBytes = static_cast<uint64_t>(layout.maxSectionsPerBatch) * 32ull;
  layout.biomePrefixSumBytes = prefixSumBytes(layout.maxSectionsPerBatch);
  return layout;
}

void mixLayoutValue(uint64_t &hash, uint64_t value) {
  hash ^= value;
  hash *= kFnvPrime;
}

uint64_t hashBufferLayout(const WorldgenCase &c) {
  const ValidationBufferLayout layout = makeValidationBufferLayout(c);
  uint64_t hash = kFnvOffset;
  mixLayoutValue(hash, layout.sectionsPerColumn);
  mixLayoutValue(hash, layout.blocksPerSection);
  mixLayoutValue(hash, layout.biomeSamplesPerSection);
  mixLayoutValue(hash, layout.biomePaletteCapacity);
  mixLayoutValue(hash, layout.sectionOutputStride);
  mixLayoutValue(hash, layout.sectionBlockOffset);
  mixLayoutValue(hash, layout.sectionBlockBytes);
  mixLayoutValue(hash, layout.sectionLightBytes);
  mixLayoutValue(hash, layout.maxColumnsPerBatch);
  mixLayoutValue(hash, layout.maxSectionsPerBatch);
  mixLayoutValue(hash, layout.maxSectionOutputBytes);
  mixLayoutValue(hash, layout.densityValuesPerSection);
  mixLayoutValue(hash, layout.densityChannelCount);
  mixLayoutValue(hash, layout.densityChannelStrideBytes);
  mixLayoutValue(hash, layout.densityOutputBytes);
  mixLayoutValue(hash, layout.blockOutputBytes);
  mixLayoutValue(hash, layout.blockStagingBytes);
  mixLayoutValue(hash, layout.phase1TaskBytes);
  mixLayoutValue(hash, layout.phase1PrefixSumBytes);
  mixLayoutValue(hash, layout.phase2TaskBytes);
  mixLayoutValue(hash, layout.phase2PrefixSumBytes);
  mixLayoutValue(hash, layout.phase3TaskBytes);
  mixLayoutValue(hash, layout.phase3PrefixSumBytes);
  mixLayoutValue(hash, layout.columnInfoBytes);
  mixLayoutValue(hash, layout.biomeTaskBytes);
  mixLayoutValue(hash, layout.biomePrefixSumBytes);
  return hash;
}

uint64_t hashDescriptorLayout() {
  constexpr uint32_t values[] = {
      0, 1, 2, 3, 4, 5,
      0, 1, 2, 3, 4, 5, 6, 7,
      1, 2, 3, 6, 7, 8, 9,
      0, 1, 2, 3, 4, 5, 6,
      0, 1, 2, 3, 4, 5,
  };
  uint64_t hash = kFnvOffset;
  for (uint32_t value : values) {
    mixLayoutValue(hash, value);
  }
  return hash;
}

uint64_t hashRuntimeKey(const WorldgenCase &c) {
  uint64_t hash = kFnvOffset;
  hashString(hash, "worldgen-runtime-key-v1;");
  hashInt(hash, c.options.enableTransferQueue);
  hashInt(hash, c.options.enableTimelineSemaphore);
  hashInt(hash, c.options.enableShaderCache);
#if defined(_MSC_VER)
  hashString(hash, "msvc");
  hashInt(hash, _MSC_VER);
#elif defined(__clang__)
  hashString(hash, "clang");
  hashInt(hash, __clang_major__);
  hashInt(hash, __clang_minor__);
#elif defined(__GNUC__)
  hashString(hash, "gcc");
  hashInt(hash, __GNUC__);
  hashInt(hash, __GNUC_MINOR__);
#else
  hashString(hash, "unknown-compiler");
#endif
  return hash;
}

std::string boolText(bool value) {
  return value ? "true" : "false";
}

std::string makeArtifact(const WorldgenCase &c, std::string_view producer = "archive") {
  if (!c.options.enableAquifer || !c.options.enableOreVein ||
      !c.options.enableBiomeOutput || !c.options.enableBlockGeneration) {
    throw std::runtime_error("gpu_validation requires aquifer, ore vein, biome output, and block generation enabled");
  }
  if (!fs::exists(c.irDir)) {
    throw std::runtime_error("case IR directory does not exist: " + c.irDir.string());
  }
  if (!c.benchmarkDir.empty() && !fs::exists(c.benchmarkDir)) {
    throw std::runtime_error("case benchmark directory does not exist: " + c.benchmarkDir.string());
  }

  const uint64_t inputHash = hashInputFiles(c);
  const uint64_t specHash = hashPipelineSpec(c);
  const uint64_t bufferLayoutHash = hashBufferLayout(c);
  const uint64_t descriptorLayoutHash = hashDescriptorLayout();
  const uint64_t runtimeHash = hashRuntimeKey(c);
  const uint64_t blocksHash = hashChunkFiles(c, "gpu_block_results");
  const uint64_t biomesHash = hashChunkFiles(c, "gpu_biome_results");

  uint64_t compatibility = kFnvOffset;
  hashString(compatibility, c.id);
  hashInt(compatibility, c.version);
  hashHex64(compatibility, inputHash);
  hashHex64(compatibility, specHash);

  uint64_t shaderVariant = kFnvOffset;
  hashString(shaderVariant, c.options.phase3Variant);
  hashInt(shaderVariant, c.options.enableAquifer);
  hashInt(shaderVariant, c.options.enableOreVein);
  hashInt(shaderVariant, c.options.enableBiomeOutput);
  hashInt(shaderVariant, c.options.enableBlockGeneration);

  std::ostringstream out;
  out << "{\n";
  out << "  \"artifactVersion\": 1,\n";
  out << "  \"caseId\": \"" << jsonEscape(c.id) << "\",\n";
  out << "  \"caseVersion\": " << c.version << ",\n";
  out << "  \"generatorVersion\": \"current-pre-worldgen-validator\",\n";
  out << "  \"producer\": \"" << jsonEscape(producer) << "\",\n";
  out << "  \"caseInputHash\": \"fnv1a64:" << hex64(inputHash) << "\",\n";
  out << "  \"pipelineSpecHash\": \"fnv1a64:" << hex64(specHash) << "\",\n";
  out << "  \"compatibilityKey\": \"fnv1a64:" << hex64(compatibility) << "\",\n";
  out << "  \"runtimeKey\": \"fnv1a64:" << hex64(runtimeHash) << "\",\n";
  out << "  \"shaderVariantKey\": \"fnv1a64:" << hex64(shaderVariant) << "\",\n";
  out << "  \"glslHash\": \"pending:worldgen-shader-builder\",\n";
  out << "  \"spirvHash\": \"pending:worldgen-shader-builder\",\n";
  out << "  \"bufferLayoutHash\": \"fnv1a64:" << hex64(bufferLayoutHash) << "\",\n";
  out << "  \"descriptorLayoutHash\": \"fnv1a64:" << hex64(descriptorLayoutHash) << "\",\n";
  if (blocksHash == 0) {
    out << "  \"blocksBytesHash\": \"pending:gpu-output-readback\",\n";
  } else {
    out << "  \"blocksBytesHash\": \"fnv1a64:" << hex64(blocksHash) << "\",\n";
  }
  if (biomesHash == 0) {
    out << "  \"biomeOutputHash\": \"pending:gpu-output-readback\",\n";
  } else {
    out << "  \"biomeOutputHash\": \"fnv1a64:" << hex64(biomesHash) << "\",\n";
  }
  out << "  \"metadata\": {\n";
  out << "    \"irDir\": \"" << jsonEscape(c.irDirFromCase) << "\",\n";
  if (!c.benchmarkDirFromCase.empty()) {
    out << "    \"benchmarkDir\": \"" << jsonEscape(c.benchmarkDirFromCase) << "\",\n";
  }
  out << "    \"inputBinaryCount\": " << listCaseInputFiles(c).size() << ",\n";
  out << "    \"sectionRequestCount\": " << c.sections.size() << ",\n";
  out << "    \"outputChunkCount\": " << c.outputChunks.size() << ",\n";
  out << "    \"world\": {\"minY\": " << c.config.minY
      << ", \"maxY\": " << c.config.maxY
      << ", \"height\": " << c.config.height
      << ", \"seaLevel\": " << c.config.seaLevel
      << ", \"lavaLevel\": " << c.config.lavaLevel
      << ", \"worldSeed\": " << c.config.worldSeed << "},\n";
  out << "    \"options\": {\"enableAquifer\": " << boolText(c.options.enableAquifer)
      << ", \"enableOreVein\": " << boolText(c.options.enableOreVein)
      << ", \"enableBiomeOutput\": " << boolText(c.options.enableBiomeOutput)
      << ", \"enableBlockGeneration\": " << boolText(c.options.enableBlockGeneration)
      << ", \"enableBeardifier\": " << boolText(c.options.enableBeardifier)
      << ", \"enableTransferQueue\": " << boolText(c.options.enableTransferQueue)
      << ", \"enableTimelineSemaphore\": " << boolText(c.options.enableTimelineSemaphore)
      << ", \"enableShaderCache\": " << boolText(c.options.enableShaderCache)
      << ", \"phase3Variant\": \"" << jsonEscape(c.options.phase3Variant)
      << "\", \"workgroupSize\": " << c.options.workgroupSize
      << ", \"maxColumnsPerBatch\": " << c.options.maxColumnsPerBatch
      << ", \"regionPoolCapacity\": " << c.options.regionPoolCapacity << "}\n";
  out << "  }\n";
  out << "}\n";
  return out.str();
}

fs::path goldenPathFor(const WorldgenCase &c) {
  return c.casePath.parent_path().parent_path() / "golden" / (c.id + ".artifact.json");
}

fs::path outPathFor(const WorldgenCase &c, const fs::path &outDir) {
  fs::path dir = outDir.empty() ? c.casePath.parent_path().parent_path() / "out" : outDir;
  return dir / (c.id + ".artifact.json");
}

void writeTextFile(const fs::path &path, const std::string &text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    throw std::runtime_error("failed to write " + path.string());
  }
  out << text;
}

std::string trimRight(std::string value) {
  while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ' || value.back() == '\t')) {
    value.pop_back();
  }
  return value;
}

std::optional<std::string> artifactStringField(const std::string &json, const std::string &key) {
  return jsonString(json, key);
}

std::optional<std::string> artifactNumberField(const std::string &json, const std::string &key) {
  std::regex re("\"" + key + "\"\\s*:\\s*(-?[0-9]+)");
  std::smatch match;
  if (std::regex_search(json, match, re)) {
    return match[1].str();
  }
  return std::nullopt;
}

struct AssertionFailure {
  std::string layer;
  std::string field;
  std::string expected;
  std::string actual;
};

void assertFieldEqual(std::vector<AssertionFailure> &failures,
                      const std::string &layer,
                      const std::string &field,
                      const std::string &expectedArtifact,
                      const std::string &actualArtifact) {
  std::optional<std::string> expected = artifactStringField(expectedArtifact, field);
  std::optional<std::string> actual = artifactStringField(actualArtifact, field);
  if (!expected) {
    expected = artifactNumberField(expectedArtifact, field);
  }
  if (!actual) {
    actual = artifactNumberField(actualArtifact, field);
  }
  if (expected != actual) {
    failures.push_back({
        layer,
        field,
        expected.value_or("<missing>"),
        actual.value_or("<missing>"),
    });
  }
}

int compareArtifacts(const fs::path &goldenPath, const fs::path &actualPath, const std::string &actual) {
  if (!fs::exists(goldenPath)) {
    std::cerr << "Golden artifact missing: " << goldenPath << "\n";
    std::cerr << "Run with --write-golden after confirming the baseline is intentional.\n";
    return 2;
  }

  const std::string expected = readTextFile(goldenPath);
  std::vector<AssertionFailure> failures;

  assertFieldEqual(failures, "case", "artifactVersion", expected, actual);
  assertFieldEqual(failures, "case", "caseId", expected, actual);
  assertFieldEqual(failures, "case", "caseVersion", expected, actual);

  assertFieldEqual(failures, "config", "caseInputHash", expected, actual);
  assertFieldEqual(failures, "config", "pipelineSpecHash", expected, actual);
  assertFieldEqual(failures, "config", "compatibilityKey", expected, actual);

  assertFieldEqual(failures, "layout", "bufferLayoutHash", expected, actual);
  assertFieldEqual(failures, "layout", "descriptorLayoutHash", expected, actual);

  assertFieldEqual(failures, "shader", "shaderVariantKey", expected, actual);
  assertFieldEqual(failures, "shader", "glslHash", expected, actual);
  assertFieldEqual(failures, "shader", "spirvHash", expected, actual);

  assertFieldEqual(failures, "output", "blocksBytesHash", expected, actual);
  assertFieldEqual(failures, "output", "biomeOutputHash", expected, actual);

  if (failures.empty()) {
    std::cout << "OK: validation assertions passed for " << actualPath << "\n";
    const auto expectedRuntime = artifactStringField(expected, "runtimeKey").value_or("<missing>");
    const auto actualRuntime = artifactStringField(actual, "runtimeKey").value_or("<missing>");
    if (expectedRuntime != actualRuntime) {
      std::cout << "NOTE: runtimeKey differs but is diagnostic-only\n";
      std::cout << "  golden runtimeKey: " << expectedRuntime << "\n";
      std::cout << "  actual runtimeKey:  " << actualRuntime << "\n";
    }
    return 0;
  }

  std::cerr << "Validation assertion failure\n";
  std::cerr << "  golden: " << goldenPath << "\n";
  std::cerr << "  actual:  " << actualPath << "\n";
  for (const auto &failure : failures) {
    std::cerr << "  [" << failure.layer << "] " << failure.field << "\n";
    std::cerr << "    expected: " << failure.expected << "\n";
    std::cerr << "    actual:   " << failure.actual << "\n";
  }

  std::istringstream expIn(expected);
  std::istringstream actIn(actual);
  std::string expLine;
  std::string actLine;
  size_t line = 1;
  while (true) {
    const bool hasExp = static_cast<bool>(std::getline(expIn, expLine));
    const bool hasAct = static_cast<bool>(std::getline(actIn, actLine));
    if (!hasExp && !hasAct) {
      break;
    }
    if (!hasExp || !hasAct || trimRight(expLine) != trimRight(actLine)) {
      std::cerr << "  first raw artifact difference line: " << line << "\n";
      std::cerr << "  expected: " << (hasExp ? expLine : "<eof>") << "\n";
      std::cerr << "  actual:   " << (hasAct ? actLine : "<eof>") << "\n";
      return 1;
    }
    ++line;
  }
  return 1;
}

void printUsage() {
  std::cout
      << "gpu_validation --case <case.json> [--producer archive|native-live]\n"
      << "               [--write-golden|--compare-golden] [--out-dir <dir>] [--native-lib <path>]\n"
      << "\n"
      << "Creates deterministic worldgen validation artifacts and runs layer-oriented assertions.\n";
}

Args parseArgs(int argc, char **argv) {
  Args args;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--case" && i + 1 < argc) {
      args.casePath = argv[++i];
    } else if (arg == "--write-golden") {
      args.writeGolden = true;
    } else if (arg == "--compare-golden") {
      args.compareGolden = true;
    } else if (arg == "--out-dir" && i + 1 < argc) {
      args.outDir = argv[++i];
    } else if (arg == "--producer" && i + 1 < argc) {
      args.producer = argv[++i];
    } else if (arg == "--native-lib" && i + 1 < argc) {
      args.nativeLib = argv[++i];
    } else if (arg == "--help" || arg == "-h") {
      printUsage();
      std::exit(0);
    } else {
      throw std::runtime_error("unknown or incomplete argument: " + arg);
    }
  }
  if (args.casePath.empty()) {
    throw std::runtime_error("--case is required");
  }
  if (args.writeGolden && args.compareGolden) {
    throw std::runtime_error("--write-golden and --compare-golden are mutually exclusive");
  }
  if (!args.writeGolden && !args.compareGolden) {
    args.compareGolden = true;
  }
  if (args.producer != "archive" && args.producer != "native-live") {
    throw std::runtime_error("--producer must be archive or native-live");
  }
  if (args.writeGolden && args.producer != "archive") {
    throw std::runtime_error("--write-golden is only supported with --producer archive");
  }
  return args;
}

} // namespace

int main(int argc, char **argv) {
  try {
    Args args = parseArgs(argc, argv);
    WorldgenCase c = loadCase(args.casePath);
    std::string producer = args.producer;
    if (producer == "native-live") {
      fs::path liveBenchmarkDir;
      runNativeLiveProducer(c, args, liveBenchmarkDir);
      c.benchmarkDir = liveBenchmarkDir;
      c.benchmarkDirFromCase = fs::relative(liveBenchmarkDir, c.casePath.parent_path()).string();
    }

    std::string artifact = makeArtifact(c, producer);
    fs::path actualPath = outPathFor(c, args.outDir);
    writeTextFile(actualPath, artifact);

    if (args.writeGolden) {
      fs::path goldenPath = goldenPathFor(c);
      writeTextFile(goldenPath, artifact);
      std::cout << "Wrote golden artifact: " << goldenPath << "\n";
      std::cout << "Wrote current artifact: " << actualPath << "\n";
      return 0;
    }

    return compareArtifacts(goldenPathFor(c), actualPath, artifact);
  } catch (const std::exception &e) {
    std::cerr << "gpu_validation: " << e.what() << "\n";
    printUsage();
    return 2;
  }
}
